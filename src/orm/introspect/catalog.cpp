#include "orm/introspect/catalog.hpp"

#include <algorithm>
#include <cctype>
#include <format>

#include "drv/mysql/introspect.hpp"
#include "drv/postgres/introspect.hpp"
#include "drv/sqlite/introspect.hpp"

namespace orm::introspect {

Report read(Db& db) {
  if(db.dialect() == Dialect::sqlite) return read_sqlite(db);
  if(db.dialect() == Dialect::postgres) return read_postgres(db);
  return read_mysql(db);
}

namespace detail {
namespace {

char lower(char c) {
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}
bool word_char(unsigned char c) {
  return c >= 0x80 || std::isalnum(c) || c == '_' || c == '$';
}
bool is(const Token& t, std::string_view text) {
  return (t.kind == Token::word || t.kind == Token::punct) && t.text == text;
}
bool is_column(const Token& t, std::string_view column) {
  if(t.kind == Token::name) return t.text == column;
  return t.kind == Token::word && std::ranges::equal(t.text, column, {}, {}, lower);
}

// MySQL の文字列の "\x" が表す文字。読み違えると、別の DEFAULT になる。
std::string unescape(char c) {
  switch(c) {
    case '0': return std::string(1, '\0');
    case 'b': return "\b";
    case 'n': return "\n";
    case 'r': return "\r";
    case 't': return "\t";
    case 'Z': return "\x1a";
    case '%': return "\\%"; // LIKE 用で、backslash も残る
    case '_': return "\\_";
    default: return std::string(1, c);
  }
}

// 括弧、PostgreSQL の cast (::type)、MySQL の文字集合の指定 (_utf8mb4'..') を除く。
std::vector<Token> simplify(const std::vector<Token>& in) {
  std::vector<Token> out;
  for(std::size_t i = 0; i < in.size(); ++i) {
    if(is(in[i], "(") || is(in[i], ")")) continue;
    if(is(in[i], "::")) {
      while(i + 1 < in.size() && (in[i + 1].kind == Token::word || in[i + 1].kind == Token::name)) ++i;
      if(i + 2 < in.size() && is(in[i + 1], "[") && is(in[i + 2], "]")) i += 2;
      continue;
    }
    if(in[i].kind == Token::word && in[i].text.starts_with('_') && i + 1 < in.size() && in[i + 1].kind == Token::string) continue;
    out.push_back(in[i]);
  }
  return out;
}

} // namespace

std::string printable(std::string_view s) {
  std::string out;
  for(unsigned char c : s) out += c < 0x20 || c == 0x7f ? std::format("\\x{:02x}", c) : std::string(1, static_cast<char>(c));
  return out;
}

std::string text(const Value& v) {
  if(auto* s = std::get_if<std::string>(&v)) return *s;
  if(auto* i = std::get_if<std::int64_t>(&v)) return std::to_string(*i);
  // MySQL の information_schema は文字列を binary で返すことがある。
  if(auto* b = std::get_if<Blob>(&v)) return {reinterpret_cast<const char*>(b->data()), b->size()};
  return {};
}

std::int64_t number(const Value& v) {
  if(auto* i = std::get_if<std::int64_t>(&v)) return *i;
  const std::string s = text(v);
  return s.empty() ? 0 : std::stoll(s);
}

std::vector<Token> tokenize(std::string_view sql, Dialect d) {
  // [name] の引用は SQLite だけ (PostgreSQL では配列)。
  const bool backslash = d == Dialect::mysql, brackets = d == Dialect::sqlite;
  std::vector<Token> out;
  std::size_t i = 0;
  const auto at = [&](std::size_t n) { return n < sql.size() ? sql[n] : '\0'; };
  while(i < sql.size()) {
    const char c = sql[i];
    if(std::isspace(static_cast<unsigned char>(c))) {
      ++i;
    } else if(c == '-' && at(i + 1) == '-') {
      while(i < sql.size() && sql[i] != '\n') ++i;
    } else if(c == '/' && at(i + 1) == '*') {
      const auto end = sql.find("*/", i + 2);
      i = end == sql.npos ? sql.size() : end + 2;
    } else if(c == '\'' || c == '"' || c == '`' || (c == '[' && brackets)) {
      const char close = c == '[' ? ']' : c;
      std::string value;
      for(++i; i < sql.size(); ++i) {
        if(backslash && c == '\'' && sql[i] == '\\' && i + 1 < sql.size()) {
          value += unescape(sql[++i]);
        } else if(sql[i] != close) {
          value += sql[i];
        } else if(at(i + 1) == close && c != '[') {
          value += sql[i++];
        } else {
          break;
        }
      }
      ++i;
      out.push_back({c == '\'' ? Token::string : Token::name, std::move(value)});
    } else if(word_char(c)) {
      std::string value;
      while(i < sql.size() && word_char(sql[i])) value += lower(sql[i++]);
      out.push_back({Token::word, std::move(value)});
    } else {
      const std::size_t n = c == ':' && at(i + 1) == ':' ? 2 : 1;
      out.push_back({Token::punct, std::string(sql.substr(i, n))});
      i += n;
    }
  }
  return out;
}

std::optional<std::vector<std::string>> enum_values(const std::vector<Token>& expr, std::string_view column) {
  const auto t = simplify(expr);
  if(t.size() < 3 || !is_column(t[0], column)) return std::nullopt;
  std::size_t first = 0, last = t.size();
  if(is(t[1], "in")) {
    first = 2;
  } else if(is(t[1], "=") && t[2].kind == Token::string && t.size() == 3) {
    first = 2;
  } else if(t.size() > 6 && is(t[1], "=") && is(t[2], "any") && is(t[3], "array") && is(t[4], "[")) {
    first = 5;
    // PostgreSQL の "... ]::text[]" の cast は除いてある。
    if(!is(t.back(), "]")) return std::nullopt;
    --last;
  } else {
    return std::nullopt;
  }
  std::vector<std::string> out;
  for(std::size_t i = first; i < last; ++i) {
    const bool value = (i - first) % 2 == 0;
    if(value ? t[i].kind != Token::string : !is(t[i], ",")) return std::nullopt;
    if(value) out.push_back(t[i].text);
  }
  if(out.empty() || (last - first) % 2 == 0) return std::nullopt;
  return out;
}

bool is_json_check(const std::vector<Token>& expr, std::string_view column) {
  auto t = simplify(expr);
  if(t.size() == 6 && is_column(t[0], column) && is(t[1], "is") && is(t[2], "null") && is(t[3], "or")) t.erase(t.begin(), t.begin() + 4);
  return t.size() == 2 && is(t[0], "json_valid") && is_column(t[1], column);
}

std::optional<Default> parse_default(Dialect d, std::string_view sql, bool numeric_column) {
  auto t = tokenize(sql, d);
  // 全体を囲む括弧と、PostgreSQL の cast を除く。
  while(t.size() > 1 && is(t.front(), "(") && is(t.back(), ")")) t = {t.begin() + 1, t.end() - 1};
  if(const auto cast = std::ranges::find_if(t, [](const Token& x) { return is(x, "::"); }); cast != t.end()) {
    if(!std::ranges::all_of(cast + 1, t.end(),
                            [](const Token& x) { return x.kind == Token::word || x.kind == Token::name || is(x, "::") || is(x, "[") || is(x, "]") || is(x, "(") || is(x, ")") || is(x, ","); }))
      return std::nullopt;
    t.erase(cast, t.end());
  }
  while(t.size() > 1 && is(t.front(), "(") && is(t.back(), ")")) t = {t.begin() + 1, t.end() - 1};
  if(t.empty()) return Default{};

  // "-12.50" の形の数値。数値の列では、末尾の 0 を落として比べられるようにする (文字列の列では値が変わる)。
  const auto as_number = [numeric_column](std::string_view s) -> std::optional<Default> {
    std::string out;
    std::size_t i = 0;
    if(i < s.size() && (s[i] == '-' || s[i] == '+')) out += s[i] == '-' ? "-" : "", ++i;
    bool digits = false, point = false;
    for(; i < s.size(); ++i) {
      if(std::isdigit(static_cast<unsigned char>(s[i])))
        digits = true;
      else if(s[i] == '.' && !point)
        point = true;
      else
        return std::nullopt;
      out += s[i];
    }
    if(!digits) return std::nullopt;
    if(point && numeric_column) {
      while(out.ends_with('0')) out.pop_back();
      if(out.ends_with('.')) out.pop_back();
      // ".0" や "-.0" は、数字が残らなくなる。
      if(out.empty() || out == "-") out = "0";
    }
    return Default{Default::number, out};
  };
  if(t.size() == 1 && t[0].kind == Token::string) {
    if(numeric_column)
      if(auto n = as_number(t[0].text)) return n;
    if(std::ranges::any_of(t[0].text, [](unsigned char c) { return c < 0x20 || c == 0x7f; })) return std::nullopt;
    return Default{Default::string, t[0].text};
  }
  if(std::ranges::all_of(t, [](const Token& x) { return x.kind == Token::word || is(x, ".") || is(x, "-") || is(x, "+"); })) {
    std::string joined;
    for(auto& x : t) joined += x.text;
    if(auto n = as_number(joined)) return n;
  }
  if(t[0].kind != Token::word) return std::nullopt;
  std::string word = t[0].text, precision;
  if(t.size() == 3 && is(t[1], "(") && is(t[2], ")")) {
  } else if(t.size() == 4 && is(t[1], "(") && t[2].kind == Token::word && t[2].text.size() == 1 && std::isdigit(static_cast<unsigned char>(t[2].text[0])) && is(t[3], ")")) {
    precision = "(" + t[2].text + ")";
  } else if(t.size() != 1) {
    return std::nullopt;
  }
  if(t.size() == 1) {
    if(word == "null") return Default{};
    if(word == "true" || word == "false") return numeric_column ? Default{Default::number, word == "true" ? "1" : "0"} : Default{Default::keyword, word};
  }
  if(word == "now" && t.size() > 1) word = "current_timestamp";
  if(word != "current_timestamp" && word != "current_date" && word != "current_time") return std::nullopt;
  return Default{Default::keyword, word + precision};
}

std::string quote_literal(Dialect d, std::string_view value) {
  std::string out = "'";
  for(char c : value) {
    if(c == '\'' || (c == '\\' && d == Dialect::mysql)) out += c;
    out += c;
  }
  return out + "'";
}

std::string render_default(Dialect d, const Default& value) {
  if(value.kind == Default::string) return quote_literal(d, value.value);
  std::string out = value.value;
  if(value.kind == Default::keyword)
    for(char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return out;
}

Table* find(Report& r, std::string_view table) {
  for(auto& t : r.schema)
    if(t.name == table) return &t;
  return nullptr;
}

Column* find(Table& t, std::string_view column) {
  for(auto& c : t.columns)
    if(c.name == column) return &c;
  return nullptr;
}

void warn(Report& r, const std::string& what, std::string_view table, std::string_view name) {
  r.warnings.push_back(what + ": " + printable(table) + (name.empty() ? "" : "." + printable(name)));
}

void lose(Report& r, const std::string& what, std::string_view table, std::string_view name) {
  warn(r, what, table, name);
  r.lost.push_back(r.warnings.back());
}

void add_index(Report& r, Table& t, const std::vector<std::string>& columns, bool unique, const std::string& name) {
  std::string expected = (unique ? "uq_" : "ix_") + t.name;
  for(auto& column : columns) {
    if(!find(t, column)) return lose(r, "index on an unread column is skipped", t.name, name);
    expected += "_" + column;
  }
  if(columns.size() == 1) {
    Column& c = *find(t, columns[0]);
    bool& flag = unique ? c.unique : c.index;
    if(flag) return warn(r, "duplicate index is skipped", t.name, name);
    flag = true;
  } else {
    const IndexDef index{columns, unique};
    if(std::ranges::contains(t.indexes, index)) return warn(r, "duplicate index is skipped", t.name, name);
    t.indexes.push_back(index);
  }
  if(name != expected) warn(r, "index name differs from " + printable(expected) + ", a migration that drops it will fail", t.name, name);
}

void add_foreign_key(Report& r, Table& t, const std::string& column, const std::string& ref_table, const std::string& ref_column, OnDelete on_delete, const std::string& name) {
  Column* c = find(t, column);
  if(!c) return lose(r, "foreign key on an unread column is skipped", t.name, column);
  if(!c->ref_table.empty()) return lose(r, "only one foreign key per column is supported", t.name, column);
  c->ref_table = ref_table;
  c->ref_column = ref_column;
  c->on_delete = on_delete;
  // SQLite の FK の名前は読めず、migration も使わない。
  if(const std::string expected = "fk_" + t.name + "_" + column; !name.empty() && name != expected)
    warn(r, "foreign key name differs from " + printable(expected) + ", a migration that drops it will fail", t.name, name);
}

} // namespace detail
} // namespace orm::introspect
