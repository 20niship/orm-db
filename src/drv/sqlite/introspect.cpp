#include "drv/sqlite/introspect.hpp"

#include <algorithm>
#include <cctype>

namespace orm::introspect {
namespace {

using detail::number;
using detail::text;
using detail::Token;

Rows query(Db& db, std::string_view sql, const std::string& name) {
  const Value param{name};
  return db.run(sql, {&param, 1});
}

void set_type(Column& c, std::string declared) {
  const std::string original = declared;
  for(char& ch : declared) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  constexpr std::string_view integers[] = {"INTEGER", "INT", "BIGINT", "SMALLINT", "TINYINT", "MEDIUMINT", "BOOLEAN"};
  constexpr std::string_view varchar = "VARCHAR(";
  if(std::ranges::contains(integers, declared)) {
    c.type = Type::int64;
  } else if(declared == "REAL" || declared == "DOUBLE" || declared == "FLOAT" || declared == "DOUBLE PRECISION") {
    c.type = Type::real;
  } else if(declared == "BLOB") {
    c.type = Type::blob;
  } else {
    c.type = Type::text;
    if(declared == "TEXT" || declared == "CLOB") return;
    if(declared.starts_with(varchar) && declared.ends_with(")")) {
      const std::string_view n = std::string_view(declared).substr(varchar.size(), declared.size() - varchar.size() - 1);
      if(!n.empty() && n.size() < 10 && std::ranges::all_of(n, [](unsigned char d) { return std::isdigit(d); })) {
        c.max_len = std::stoi(std::string(n));
        return;
      }
    }
    c.db_type = original.empty() ? "(none)" : original;
  }
}

// CREATE TABLE 文の CHECK と AUTOINCREMENT は catalog にないので、文から読む。
void read_definition(Report& r, Table& t, const std::string& sql) {
  const auto tokens = detail::tokenize(sql, Dialect::sqlite);
  for(std::size_t i = 0; i < tokens.size(); ++i) {
    if(tokens[i].kind != Token::word) continue;
    const bool on_conflict = tokens[i].text == "conflict" && i > 0 && tokens[i - 1].text == "on";
    if(tokens[i].text == "collate" || tokens[i].text == "deferrable" || on_conflict) detail::lose(r, "COLLATE, ON CONFLICT or DEFERRABLE is not read", t.name);
    if(tokens[i].text == "autoincrement") {
      for(auto& c : t.columns)
        if(c.pk) c.auto_inc = true;
    }
    if(tokens[i].text != "check" || i + 1 >= tokens.size() || tokens[i + 1].text != "(") continue;
    std::vector<Token> expr;
    int depth = 0;
    for(++i; i < tokens.size(); ++i) {
      if(tokens[i].kind == Token::punct && tokens[i].text == "(") ++depth;
      if(tokens[i].kind == Token::punct && tokens[i].text == ")") --depth;
      expr.push_back(tokens[i]);
      if(depth == 0) break;
    }
    bool known = false;
    for(auto& c : t.columns) {
      if(c.type != Type::text || c.max_len || !c.db_type.empty()) continue;
      if(auto values = detail::enum_values(expr, c.name)) {
        c.type = Type::enumeration;
        c.values = std::move(*values);
        known = true;
      } else if(detail::is_json_check(expr, c.name)) {
        c.type = Type::json;
        known = true;
      }
      if(known) break;
    }
    if(!known) detail::lose(r, "unsupported CHECK is skipped", t.name);
  }
}

void read_table(Report& r, Table& t, Db& db, bool without_rowid) {
  std::size_t keys = 0;
  for(auto& row : query(db, R"(SELECT name, type, "notnull", dflt_value, pk, hidden FROM pragma_table_xinfo(?) ORDER BY cid)", t.name).rows) {
    Column c;
    c.name = text(row[0]);
    if(number(row[5]) != 0) {
      detail::lose(r, "generated or hidden column is skipped", t.name, c.name);
      continue;
    }
    set_type(c, text(row[1]));
    c.nullable = number(row[2]) == 0;
    c.def = text(row[3]);
    c.pk = number(row[4]) != 0;
    keys += c.pk;
    t.columns.push_back(std::move(c));
  }
  // INTEGER の単独の主キーは rowid の別名なので、NOT NULL がなくても NULL にならない。
  if(keys == 1 && !without_rowid)
    for(auto& c : t.columns)
      if(c.pk && c.type == Type::int64) c.nullable = false;
  for(auto& row : query(db, "SELECT sql FROM sqlite_schema WHERE type = 'table' AND name = ?", t.name).rows) read_definition(r, t, text(row[0]));

  for(auto& row : query(db, R"(SELECT name, "unique", origin, partial FROM pragma_index_list(?) ORDER BY name)", t.name).rows) {
    const std::string name = text(row[0]);
    if(text(row[2]) == "pk") continue;
    if(number(row[3]) != 0) {
      detail::lose(r, "partial index is skipped", t.name, name);
      continue;
    }
    std::vector<std::string> columns;
    bool plain = true;
    for(auto& key : query(db, R"(SELECT name, "desc", coll FROM pragma_index_xinfo(?) WHERE "key" = 1 ORDER BY seqno)", name).rows) {
      plain = plain && !std::holds_alternative<std::monostate>(key[0]) && number(key[1]) == 0 && text(key[2]) == "BINARY";
      columns.push_back(text(key[0]));
    }
    if(plain)
      detail::add_index(r, t, columns, number(row[1]) != 0, name);
    else
      detail::lose(r, "index with an expression, DESC or COLLATE is skipped", t.name, name);
  }
}

void read_foreign_keys(Report& r, Table& t, Db& db) {
  const Rows keys = query(db, R"(SELECT id, seq, "table", "from", "to", on_update, on_delete FROM pragma_foreign_key_list(?) ORDER BY id, seq)", t.name);
  for(auto& row : keys.rows) {
    const auto parts = std::ranges::count_if(keys.rows, [&](auto& other) { return number(other[0]) == number(row[0]); });
    const std::string column = text(row[3]), ref = text(row[2]);
    if(parts != 1) {
      detail::lose(r, "composite foreign key is skipped", t.name, column);
      continue;
    }
    std::string ref_column = text(row[4]);
    // 列を省いた REFERENCES は参照先の主キー。テーブル名は大文字小文字を区別しない。
    const Value name{ref};
    const Rows real = db.run("SELECT name FROM sqlite_schema WHERE type = 'table' AND name = ? COLLATE NOCASE", {&name, 1});
    Table* target = real.rows.empty() ? nullptr : detail::find(r, text(real.rows[0][0]));
    if(target && ref_column.empty())
      for(auto& c : target->columns)
        if(c.pk) ref_column = c.name;
    if(!target || !detail::find(*target, ref_column)) {
      detail::lose(r, "foreign key to an unread column is skipped", t.name, column);
      continue;
    }
    const std::string action = text(row[6]);
    if(text(row[5]) != "NO ACTION") detail::lose(r, "ON UPDATE is not supported", t.name, column);
    if(action == "SET DEFAULT") detail::lose(r, "ON DELETE SET DEFAULT is not supported", t.name, column);
    detail::add_foreign_key(r, t, column, target->name, ref_column,
                            action == "CASCADE"    ? OnDelete::cascade
                            : action == "SET NULL" ? OnDelete::set_null
                            : action == "RESTRICT" ? OnDelete::restrict_
                                                   : OnDelete::no_action,
                            "");
  }
}

} // namespace

Report read_sqlite(Db& db) {
  Report r;
  for(auto& row : db.run("SELECT name, type, wr, strict FROM pragma_table_list WHERE schema = 'main' AND name NOT LIKE 'sqlite!_%' ESCAPE '!' ORDER BY name").rows) {
    const std::string name = text(row[0]), kind = text(row[1]);
    if(name == "_orm_migrations") {
      r.has_history = true;
    } else if(kind != "table") {
      if(kind != "shadow") detail::warn(r, kind + " is skipped", name);
    } else {
      r.schema.push_back({name, {}, {}});
      if(number(row[2]) != 0 || number(row[3]) != 0) detail::lose(r, "WITHOUT ROWID or STRICT is not read", name);
      read_table(r, r.schema.back(), db, number(row[2]) != 0);
    }
  }
  // 参照先の列を調べるので、全テーブルを読んだ後にする。
  for(auto& t : r.schema) read_foreign_keys(r, t, db);
  // view の trigger は、テーブルの作り直しでは消えない。
  for(auto& row : db.run("SELECT tbl_name, name FROM sqlite_schema WHERE type = 'trigger'").rows)
    (detail::find(r, text(row[0])) ? detail::lose : detail::warn)(r, "trigger is not read", text(row[0]), text(row[1]));
  return r;
}

} // namespace orm::introspect
