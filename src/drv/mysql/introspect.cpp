#include "drv/mysql/introspect.hpp"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>

namespace orm::introspect {
namespace {

using detail::number;
using detail::text;

struct Source {
  std::string column_type, collation, table_collation;
};

// column_type の表記を列の型にする。MariaDB は整数に表示幅が付く。
void set_type(Column& c, const Source& s) {
  const std::string& type = s.column_type;
  const int size = static_cast<int>(type.size());
  int a = 0, b = 0, end = 0;
  const auto matches = [&](const char* format) {
    end = 0;
    return std::sscanf(type.c_str(), format, &a, &end) == 1 && end == size;
  };
  if(type == "tinyint(1)") {
    c.type = Type::boolean;
  } else if(type == "int" || matches("int(%d)%n")) {
    c.type = Type::int32;
  } else if(type == "bigint" || matches("bigint(%d)%n")) {
    c.type = Type::int64;
  } else if(type == "double") {
    c.type = Type::real;
  } else if(type == "longblob") {
    c.type = Type::blob;
  } else if(type == "datetime(6)") {
    c.type = Type::timestamp;
  } else if(type == "date") {
    c.type = Type::date;
  } else if(type == "time(6)") {
    c.type = Type::time;
  } else if(type == "json") {
    c.type = Type::json;
  } else if(type == "longtext") {
    c.type = Type::text;
  } else if(type == "char(36)") {
    c.type = Type::uuid;
  } else if(matches("varchar(%d)%n")) {
    c.type = Type::text;
    c.max_len = a;
    // enum の列は大文字小文字を区別する collation にしてある。
    if(a == 255 && s.collation == "utf8mb4_bin" && s.table_collation != "utf8mb4_bin") c.type = Type::enumeration, c.max_len = 0;
  } else if(end = 0; std::sscanf(type.c_str(), "decimal(%d,%d)%n", &a, &b, &end) == 2 && end == size && a >= 1 && a <= 18 && b >= 0 && b <= a) {
    c.type = Type::decimal;
    c.precision = a;
    c.scale = b;
  } else {
    c.type = Type::text;
    c.db_type = type;
  }
}

} // namespace

Report read_mysql(Db& db) {
  Report r;
  const bool mariadb = text(db.run("SELECT VERSION()").rows.at(0).at(0)).contains("MariaDB");
  std::map<std::string, std::string> collations;
  for(auto& row : db.run("SELECT table_name, table_type, table_collation FROM information_schema.tables WHERE table_schema = DATABASE() ORDER BY table_name").rows) {
    const std::string name = text(row[0]);
    if(name == "_orm_migrations") {
      r.has_history = true;
    } else if(text(row[1]) == "BASE TABLE") {
      r.schema.push_back({name, {}, {}});
      collations[name] = text(row[2]);
    } else {
      detail::warn(r, "view is skipped", name);
    }
  }

  for(auto& row : db.run("SELECT table_name, column_name, column_type, is_nullable, column_default, extra, collation_name, column_key "
                         "FROM information_schema.columns WHERE table_schema = DATABASE() ORDER BY table_name, ordinal_position")
                    .rows) {
    Table* t = detail::find(r, text(row[0]));
    if(!t) continue;
    Column c;
    c.name = text(row[1]);
    const std::string extra = text(row[5]);
    if(extra.contains("VIRTUAL GENERATED") || extra.contains("STORED GENERATED") || extra.contains("PERSISTENT")) {
      detail::warn(r, "generated column is skipped", t->name, c.name);
      continue;
    }
    set_type(c, {text(row[2]), text(row[6]), collations[t->name]});
    c.nullable = text(row[3]) == "YES";
    c.auto_inc = extra.contains("auto_increment");
    if(extra.contains("on update")) detail::warn(r, "ON UPDATE is not supported", t->name, c.name);
    if(!std::holds_alternative<std::monostate>(row[4])) {
      c.def = text(row[4]);
      // MariaDB は SQL の式で返す。MySQL は文字列の定数を引用符なしで返すので、付け直す。
      const bool number_type = c.type == Type::boolean || c.type == Type::int32 || c.type == Type::int64 || c.type == Type::real || c.type == Type::decimal;
      if(mariadb) {
        if(c.def == "NULL") c.def.clear();
      } else if(!extra.contains("DEFAULT_GENERATED") && !number_type && !c.def.starts_with("CURRENT_TIMESTAMP")) {
        c.def = detail::quote_literal(Dialect::mysql, c.def);
      } else if(extra.contains("DEFAULT_GENERATED") && !c.def.starts_with("CURRENT_TIMESTAMP")) {
        c.def = "(" + c.def + ")";
      }
    }
    t->columns.push_back(std::move(c));
  }

  // MySQL の外部キーが自動で作る index は、制約と同じ名前になる。
  const Rows keys = db.run("SELECT k.table_name, k.constraint_name, k.column_name, k.referenced_table_name, k.referenced_column_name, r.delete_rule, r.update_rule, "
                           "k.referenced_table_schema = DATABASE() "
                           "FROM information_schema.key_column_usage k JOIN information_schema.referential_constraints r "
                           "ON r.constraint_schema = k.constraint_schema AND r.constraint_name = k.constraint_name AND r.table_name = k.table_name "
                           "WHERE k.table_schema = DATABASE() ORDER BY k.table_name, k.constraint_name, k.ordinal_position");
  std::set<std::pair<std::string, std::string>> fk_names;
  for(auto& row : keys.rows) fk_names.emplace(text(row[0]), text(row[1]));

  const Rows indexes = db.run("SELECT table_name, index_name, non_unique, column_name, sub_part, index_type "
                              "FROM information_schema.statistics WHERE table_schema = DATABASE() ORDER BY table_name, index_name, seq_in_index");
  for(std::size_t i = 0; i < indexes.rows.size();) {
    const auto& row = indexes.rows[i];
    const std::string table = text(row[0]), name = text(row[1]);
    std::vector<std::string> columns;
    bool plain = true;
    for(; i < indexes.rows.size() && text(indexes.rows[i][0]) == table && text(indexes.rows[i][1]) == name; ++i) {
      const auto& part = indexes.rows[i];
      plain = plain && !std::holds_alternative<std::monostate>(part[3]) && std::holds_alternative<std::monostate>(part[4]) && text(part[5]) == "BTREE";
      columns.push_back(text(part[3]));
    }
    Table* t = detail::find(r, table);
    if(!t) continue;
    const bool unique = number(row[2]) == 0;
    if(name == "PRIMARY") {
      for(auto& column : columns)
        if(Column* c = detail::find(*t, column)) c->pk = true;
    } else if(!unique && columns.size() == 1 && (name.starts_with("fk_") || fk_names.contains({table, name}))) {
      // FK を外しても自動の index は残る (migration が作る FK の名前は fk_ で始まる)。
      // 名前だけでは利用者の index と区別できないので、FK も ORM の命名もない場合は知らせる。
      if(!fk_names.contains({table, name}) && name != "fk_" + table + "_" + columns[0]) detail::warn(r, "index named like a foreign key is skipped", table, name);
      continue;
    } else if(!plain) {
      detail::warn(r, "prefix, expression or non-btree index is skipped", table, name);
    } else {
      detail::add_index(r, *t, columns, unique, name);
    }
  }

  for(auto& row : keys.rows) {
    Table* t = detail::find(r, text(row[0]));
    if(!t) continue;
    const std::string name = text(row[1]), column = text(row[2]), action = text(row[5]);
    const auto parts = std::ranges::count_if(keys.rows, [&](auto& other) { return text(other[0]) == t->name && text(other[1]) == name; });
    Table* target = detail::find(r, text(row[3]));
    if(parts != 1 || number(row[7]) == 0 || !target || !detail::find(*target, text(row[4]))) {
      detail::warn(r, "composite or cross-database foreign key is skipped", t->name, name);
      continue;
    }
    if(const std::string update = text(row[6]); update != "NO ACTION" && update != "RESTRICT") detail::warn(r, "ON UPDATE is not supported", t->name, name);
    if(action == "SET DEFAULT") detail::warn(r, "ON DELETE SET DEFAULT is not supported", t->name, name);
    detail::add_foreign_key(r, *t, column, target->name, text(row[4]),
                            action == "CASCADE"    ? OnDelete::cascade
                            : action == "SET NULL" ? OnDelete::set_null
                            : action == "RESTRICT" ? OnDelete::restrict_
                                                   : OnDelete::no_action,
                            name);
  }

  // MariaDB の CHECK の名前はテーブルごと。MySQL の check_constraints には table_name がない。
  const Rows checks = db.run(mariadb ? "SELECT table_name, constraint_name, check_clause FROM information_schema.check_constraints WHERE constraint_schema = DATABASE()"
                                     : "SELECT t.table_name, c.constraint_name, c.check_clause FROM information_schema.table_constraints t "
                                       "JOIN information_schema.check_constraints c ON c.constraint_schema = t.constraint_schema AND c.constraint_name = t.constraint_name "
                                       "WHERE t.table_schema = DATABASE() AND t.constraint_type = 'CHECK'");
  for(auto& row : checks.rows) {
    Table* t = detail::find(r, text(row[0]));
    if(!t) continue;
    const std::string name = text(row[1]);
    std::string clause = text(row[2]);
    // MySQL は引用符を \' の形で返す。
    if(!mariadb) {
      std::string plain;
      for(std::size_t i = 0; i < clause.size(); ++i) {
        if(clause[i] == '\\' && i + 1 < clause.size()) ++i;
        plain += clause[i];
      }
      clause = std::move(plain);
    }
    const auto expr = detail::tokenize(clause, Dialect::mysql);
    bool known = false;
    for(auto& c : t->columns) {
      // DB の既定が utf8mb4_bin だと collation では enum と分からないので、VARCHAR(255) の CHECK も読む。
      if((c.type == Type::enumeration && c.values.empty()) || (c.type == Type::text && c.max_len == 255)) {
        if(auto values = detail::enum_values(expr, c.name)) c.type = Type::enumeration, c.max_len = 0, c.values = std::move(*values), known = true;
        if(known && name != "ck_" + t->name + "_" + c.name) detail::warn(r, "CHECK name differs from the ORM naming, a migration that drops it will fail", t->name, name);
      } else if(mariadb && c.type == Type::text && !c.max_len && detail::is_json_check(expr, c.name)) {
        c.type = Type::json; // MariaDB の JSON は LONGTEXT と CHECK の別名
        known = true;
      }
      if(known) break;
    }
    if(!known) detail::warn(r, "unsupported CHECK is skipped", t->name, name);
  }
  return r;
}

} // namespace orm::introspect
