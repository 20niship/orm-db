#include "orm/introspect/codegen.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <map>
#include <set>

#include "orm/migrate/ddl.hpp"

namespace orm::introspect {
namespace {

using detail::printable;

// ---- C++ の出力 ----

// DB から来た文字列は、必ずこの関数を通して出力する。改行や引用符でリテラルの外に出られないようにする。
std::string literal(std::string_view s) {
  std::string out = "\"";
  for(unsigned char c : s) {
    if(c == '"' || c == '\\' || c == '?')
      out += std::string("\\") + static_cast<char>(c);
    else if(c >= 0x20 && c < 0x7f)
      out += static_cast<char>(c);
    else
      out += std::format("\\{:03o}", c); // 8 進は 3 桁で終わるので、次の文字とつながらない
  }
  return out + "\"";
}

// annotation の文字列は 127 byte まで。制御文字は migration の SQL の区切りを壊せる。
bool usable(std::string_view name) {
  return !name.empty() && name.size() <= 127 && std::ranges::none_of(name, [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

// C++ の名前にできない語。keyword と、include するヘッダや GCC が定義するマクロ。
bool reserved(std::string_view s) {
  static const std::set<std::string_view> words{"alignas",
                                                "alignof",
                                                "and",
                                                "and_eq",
                                                "asm",
                                                "atomic_cancel",
                                                "atomic_commit",
                                                "atomic_noexcept",
                                                "auto",
                                                "bitand",
                                                "bitor",
                                                "bool",
                                                "break",
                                                "case",
                                                "catch",
                                                "char",
                                                "char8_t",
                                                "char16_t",
                                                "char32_t",
                                                "class",
                                                "compl",
                                                "concept",
                                                "const",
                                                "consteval",
                                                "constexpr",
                                                "constinit",
                                                "const_cast",
                                                "continue",
                                                "contract_assert",
                                                "co_await",
                                                "co_return",
                                                "co_yield",
                                                "decltype",
                                                "default",
                                                "delete",
                                                "do",
                                                "double",
                                                "dynamic_cast",
                                                "else",
                                                "enum",
                                                "explicit",
                                                "export",
                                                "extern",
                                                "false",
                                                "float",
                                                "for",
                                                "friend",
                                                "goto",
                                                "if",
                                                "inline",
                                                "int",
                                                "long",
                                                "mutable",
                                                "namespace",
                                                "new",
                                                "noexcept",
                                                "not",
                                                "not_eq",
                                                "nullptr",
                                                "operator",
                                                "or",
                                                "or_eq",
                                                "private",
                                                "protected",
                                                "public",
                                                "reflexpr",
                                                "register",
                                                "reinterpret_cast",
                                                "requires",
                                                "return",
                                                "short",
                                                "signed",
                                                "sizeof",
                                                "static",
                                                "static_assert",
                                                "static_cast",
                                                "struct",
                                                "switch",
                                                "synchronized",
                                                "template",
                                                "this",
                                                "thread_local",
                                                "throw",
                                                "true",
                                                "try",
                                                "typedef",
                                                "typeid",
                                                "typename",
                                                "union",
                                                "unsigned",
                                                "using",
                                                "virtual",
                                                "void",
                                                "volatile",
                                                "wchar_t",
                                                "while",
                                                "xor",
                                                "xor_eq",
                                                "NULL",
                                                "assert",
                                                "errno",
                                                "offsetof",
                                                "stdin",
                                                "stdout",
                                                "stderr",
                                                "EOF",
                                                "linux",
                                                "unix",
                                                "i386",
                                                "BUFSIZ",
                                                "FILENAME_MAX",
                                                "CHAR_BIT"};
  if(words.contains(s) || s.ends_with("_MAX") || s.ends_with("_MIN") || s.ends_with("_C")) return true;
  // errno と signal のマクロ (EPERM, SIGINT など)。
  return s.size() > 2 && (s[0] == 'E' || s.starts_with("SIG")) && std::ranges::all_of(s, [](unsigned char c) { return std::isupper(c) || std::isdigit(c); });
}

bool is_identifier(std::string_view s) {
  if(s.empty() || std::isdigit(static_cast<unsigned char>(s[0])) || s[0] == '_' || s.contains("__") || reserved(s)) return false;
  return std::ranges::all_of(s, [](unsigned char c) { return c < 0x80 && (std::isalnum(c) || c == '_'); });
}

// taken にない C++ の名前にする。
std::string identifier(std::string_view name, std::set<std::string>& taken) {
  std::string base;
  for(unsigned char c : name) {
    const char next = c < 0x80 && std::isalnum(c) ? static_cast<char>(c) : '_';
    if(next != '_' || (!base.empty() && base.back() != '_')) base += next;
  }
  if(!is_identifier(base)) base = "x_" + base;
  std::string out = base;
  for(int i = 2; taken.contains(out) || !is_identifier(out); ++i) out = base + (base.ends_with('_') ? "" : "_") + std::to_string(i);
  taken.insert(out);
  return out;
}

bool numeric(Type t) {
  return t == Type::boolean || t == Type::int32 || t == Type::int64 || t == Type::real || t == Type::decimal;
}

std::string cpp_type(const Column& c, const std::string& enum_name) {
  switch(c.type) {
    case Type::boolean: return "bool";
    case Type::int32: return "::std::int32_t";
    case Type::int64: return "::std::int64_t";
    case Type::real: return "double";
    case Type::blob: return "::orm::Blob";
    case Type::timestamptz: return "::std::chrono::sys_time<::std::chrono::microseconds>";
    case Type::timestamp: return "::std::chrono::local_time<::std::chrono::microseconds>";
    case Type::date: return "::std::chrono::year_month_day";
    case Type::time: return "::std::chrono::microseconds";
    case Type::enumeration: return enum_name;
    case Type::decimal: return std::format("::orm::Decimal<{}, {}>", c.precision, c.scale);
    case Type::uuid: return "::orm::Uuid";
    case Type::json: return "::orm::Json";
    case Type::text: break;
  }
  return "::std::string";
}

std::string annotations(const std::vector<std::string>& list) {
  std::string out;
  for(auto& a : list) out += (out.empty() ? "[[=" : ", =") + a;
  return out.empty() ? out : out + "]] ";
}

struct Model {
  const Table* table;
  std::string name;
  std::vector<const Column*> columns;
};

// ---- 比較 ----

std::string describe_index(const IndexDef& i) {
  std::string out = i.unique ? "unique index (" : "index (";
  for(std::size_t n = 0; n < i.columns.size(); ++n) out += (n ? ", " : "") + printable(i.columns[n]);
  return out + ")";
}

std::vector<IndexDef> indexes(const Table& t) {
  std::vector<IndexDef> out = t.indexes;
  for(auto& c : t.columns) {
    if(c.unique) out.push_back({{c.name}, true});
    if(c.index) out.push_back({{c.name}, false});
  }
  return out;
}

bool same_default(Dialect d, const Column& a, const Column& b) {
  const bool number = numeric(a.type);
  const auto x = detail::parse_default(d, a.def, number), y = detail::parse_default(d, b.def, number);
  return x && y ? *x == *y : a.def == b.def;
}

// MySQL の文字列の型は、index の有無で変わる。
void mark_composite(Schema& s) {
  for(auto& t : s)
    for(auto& i : t.indexes)
      for(auto& name : i.columns)
        for(auto& c : t.columns)
          if(c.name == name) c.composite = true;
}

void compare_column(const migrate::DdlDialect& g, const std::string& where, const Column& e, const Column& a, std::vector<std::string>& out) {
  const Dialect d = g.dialect();
  // 実 DB の列は key の有無を型の判定に使わない (VARCHAR には長さがある)。
  Column bare{};
  bare.type = a.type;
  bare.max_len = a.max_len;
  bare.precision = a.precision;
  bare.scale = a.scale;
  const std::string expected = g.type(e), actual = a.db_type.empty() ? g.type(bare) : a.db_type;
  if(!a.db_type.empty() || expected != actual) out.push_back("type of " + where + ": expected " + expected + ", found " + printable(actual));
  if(e.nullable != a.nullable) out.push_back(where + (e.nullable ? ": expected NULL, found NOT NULL" : ": expected NOT NULL, found NULL"));
  if(!same_default(d, e, a)) out.push_back("default of " + where + ": expected '" + printable(e.def) + "', found '" + printable(a.def) + "'");
  if(e.pk != a.pk) out.push_back(where + (e.pk ? ": not in the primary key" : ": unexpectedly in the primary key"));
  if(e.auto_inc != a.auto_inc) out.push_back(where + (e.auto_inc ? ": auto_increment is missing" : ": unexpected auto_increment"));

  const auto checked = [&](const Column& c) {
    if(c.type == Type::enumeration) return !c.values.empty();
    return c.type == Type::json && d == Dialect::sqlite;
  };
  auto ev = e.values, av = a.values;
  std::ranges::sort(ev);
  std::ranges::sort(av);
  if(checked(e) != checked(a) || (checked(e) && (e.type != a.type || ev != av))) out.push_back("CHECK of " + where + " differs");

  if(e.ref_table != a.ref_table || e.ref_column != a.ref_column || e.on_delete != a.on_delete) {
    const auto describe = [](const Column& c) {
      static constexpr const char* actions[] = {"NO ACTION", "CASCADE", "SET NULL", "RESTRICT"};
      return c.ref_table.empty() ? std::string("none") : printable(c.ref_table) + "." + printable(c.ref_column) + " ON DELETE " + actions[static_cast<int>(c.on_delete)];
    };
    out.push_back("foreign key of " + where + ": expected " + describe(e) + ", found " + describe(a));
  }
}

} // namespace

std::string header(const Schema& schema, Dialect d, std::vector<std::string>& warnings) {
  // schema() は生成する関数の名前。
  std::set<std::string> types{"schema"};
  std::vector<Model> models;
  for(auto& t : schema) {
    if(!usable(t.name)) {
      warnings.push_back("table with an unusable name is skipped: " + printable(t.name));
      continue;
    }
    Model m{&t, {}, {}};
    for(auto& c : t.columns) {
      if(usable(c.name))
        m.columns.push_back(&c);
      else
        warnings.push_back("column with an unusable name is skipped: " + printable(t.name) + "." + printable(c.name));
    }
    if(m.columns.empty()) {
      warnings.push_back("table without columns is skipped: " + printable(t.name));
      continue;
    }
    m.name = identifier(t.name, types);
    models.push_back(std::move(m));
  }
  const auto model_of = [&](const std::string& table) -> const Model* {
    for(auto& m : models)
      if(m.table->name == table) return &m;
    return nullptr;
  };

  std::string enums, declarations, structs, list;
  for(auto& m : models) {
    declarations += "struct " + m.name + ";\n";
    list += (list.empty() ? "" : ", ") + ("::pulled::" + m.name);

    std::vector<std::string> on_struct;
    if(m.name != m.table->name) on_struct.push_back("::orm::table(" + literal(m.table->name) + ")");
    for(auto& index : m.table->indexes) {
      std::string columns;
      bool ok = true;
      for(auto& name : index.columns) {
        ok = ok && !name.contains(',') && std::ranges::any_of(m.columns, [&](const Column* c) { return c->name == name; });
        columns += (columns.empty() ? "" : ",") + name;
      }
      if(ok && columns.size() <= 127)
        on_struct.push_back((index.unique ? "::orm::composite_unique(" : "::orm::composite_index(") + literal(columns) + ")");
      else
        warnings.push_back("composite index cannot be written: " + printable(m.table->name) + " (" + printable(columns) + ")");
    }

    std::set<std::string> members{m.name};
    std::string body;
    const auto keys = std::ranges::count_if(m.columns, [](const Column* c) { return c->pk; });
    for(const Column* c : m.columns) {
      const std::string where = printable(m.table->name) + "." + printable(c->name);
      const std::string member = identifier(c->name, members);
      std::vector<std::string> list_of;
      if(member != c->name) list_of.push_back("::orm::column(" + literal(c->name) + ")");
      if(c->pk) list_of.push_back("::orm::primary_key");
      if(c->auto_inc) {
        if(c->pk && !c->nullable && keys == 1 && (c->type == Type::int32 || c->type == Type::int64))
          list_of.push_back("::orm::auto_increment");
        else
          warnings.push_back("auto_increment is not written: " + where);
      }
      if(c->unique) list_of.push_back("::orm::unique");
      if(c->index) list_of.push_back("::orm::index");
      if(c->max_len > 0) list_of.push_back(std::format("::orm::max_length({})", c->max_len));
      if(!c->def.empty()) {
        // 定数だけを解析して書き直す。DB の式をそのまま SQL として持ち込まない。
        const auto value = detail::parse_default(d, c->def, numeric(c->type));
        const std::string sql = value ? detail::render_default(d, *value) : std::string();
        if(!value || sql.size() > 127)
          warnings.push_back("default is not a short constant and is not written: " + where);
        else if(!sql.empty())
          list_of.push_back("::orm::default_sql(" + literal(sql) + ")");
      }
      if(!c->ref_table.empty()) {
        const Model* target = model_of(c->ref_table);
        if(target && usable(c->ref_column) && std::ranges::any_of(target->columns, [&](const Column* x) { return x->name == c->ref_column; })) {
          static constexpr const char* actions[] = {"", ", ::orm::OnDelete::cascade", ", ::orm::OnDelete::set_null", ", ::orm::OnDelete::restrict_"};
          list_of.push_back("::orm::references(^^::pulled::" + target->name + ", " + literal(c->ref_column) + actions[static_cast<int>(c->on_delete)] + ")");
        } else {
          warnings.push_back("foreign key to a skipped column is not written: " + where);
        }
      }

      Column written = *c;
      std::string enum_name;
      if(written.type == Type::enumeration) {
        std::set<std::string_view> seen;
        const bool ok = !c->values.empty() && std::ranges::all_of(c->values, [&](const std::string& v) { return is_identifier(v) && seen.insert(v).second; });
        if(ok) {
          enum_name = identifier(m.name + "_" + member, types);
          enums += "enum class " + enum_name + " {";
          for(std::size_t i = 0; i < c->values.size(); ++i) enums += (i ? ", " : " ") + c->values[i];
          enums += " };\n";
          enum_name = "::pulled::" + enum_name;
        } else {
          warnings.push_back("enum values are not C++ names, read as std::string: " + where);
          written.type = Type::text;
        }
      }
      if(!c->db_type.empty()) warnings.push_back("unsupported type " + printable(c->db_type) + " is read as std::string: " + where);
      std::string type = cpp_type(written, enum_name);
      if(c->nullable) type = "::std::optional<" + type + ">";
      body += "  " + annotations(list_of) + type + " " + member + ";\n";
    }
    structs += "struct " + annotations(on_struct) + m.name + " {\n" + body + "};\n\n";
  }

  return "// Generated by orm pull. Check it against the database with drift.\n"
         "#pragma once\n"
         "#include <chrono>\n#include <cstdint>\n#include <optional>\n#include <string>\n\n"
         "#include \"orm/schema.hpp\"\n\n"
         "namespace pulled {\n\n" +
         enums + (enums.empty() ? "" : "\n") + declarations + "\n" + structs + "inline ::orm::Schema schema() {\n  return ::orm::schema_of<" + list + ">();\n}\n\n} // namespace pulled\n";
}

std::vector<std::string> compare(const Schema& expected, const Schema& actual, Dialect d) {
  const auto& g = migrate::ddl_for(d);
  Schema e = expected;
  mark_composite(e);
  std::vector<std::string> out;
  const auto find = [](const Schema& s, const std::string& name) -> const Table* {
    for(auto& t : s)
      if(t.name == name) return &t;
    return nullptr;
  };
  for(auto& t : e) {
    const Table* a = find(actual, t.name);
    if(!a) {
      out.push_back("missing table " + printable(t.name));
      continue;
    }
    for(auto& c : t.columns) {
      const std::string where = printable(t.name) + "." + printable(c.name);
      if(const Column* found = a->find(c.name))
        compare_column(g, where, c, *found, out);
      else
        out.push_back("missing column " + where);
    }
    for(auto& c : a->columns)
      if(!t.find(c.name)) out.push_back("extra column " + printable(t.name) + "." + printable(c.name));
    const auto want = indexes(t), have = indexes(*a);
    for(auto& i : want)
      if(!std::ranges::contains(have, i)) out.push_back("missing " + describe_index(i) + " on " + printable(t.name));
    for(auto& i : have)
      if(!std::ranges::contains(want, i)) out.push_back("extra " + describe_index(i) + " on " + printable(t.name));
  }
  for(auto& t : actual)
    if(!find(e, t.name)) out.push_back("extra table " + printable(t.name));
  return out;
}

} // namespace orm::introspect
