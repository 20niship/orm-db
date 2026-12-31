#include "orm/migrate/ddl.hpp"

#include <format>

#include "drv/mysql/ddl.hpp"
#include "drv/postgres/ddl.hpp"
#include "drv/sqlite/ddl.hpp"

namespace orm::migrate {
namespace {

const char* action(OnDelete a) {
  switch(a) {
    case OnDelete::cascade: return "CASCADE";
    case OnDelete::set_null: return "SET NULL";
    case OnDelete::restrict_: return "RESTRICT";
    default: return "NO ACTION";
  }
}

} // namespace

std::string DdlDialect::constraints(const Column& c) {
  std::string s;
  if(!c.nullable) s += " NOT NULL";
  if(!c.def.empty()) s += " DEFAULT " + c.def;
  return s;
}

std::string DdlDialect::varchar(const Column& c) {
  return std::format("VARCHAR({})", c.max_len);
}

std::string DdlDialect::column(const Column& c, bool) const {
  return q(c.name) + " " + type(c) + constraints(c);
}

std::string DdlDialect::check_expr(const Column& c) const {
  if(c.type != Type::enumeration) return {};
  std::string s = q(c.name) + " IN (";
  for(std::size_t i = 0; i < c.values.size(); ++i) {
    s += i ? ", '" : "'";
    for(char ch : c.values[i]) s += ch == '\'' ? "''" : std::string(1, ch);
    s += '\'';
  }
  return s + ")";
}

std::string DdlDialect::check(const std::string& table, const Column& c) const {
  return std::format("CONSTRAINT {} CHECK ({})", q(check_name(table, c)), check_expr(c));
}

std::string DdlDialect::fk(const std::string& table, const Column& c) const {
  return std::format("CONSTRAINT {} FOREIGN KEY ({}) REFERENCES {} ({}) ON DELETE {}", q(fk_name(table, c)), q(c.name), q(c.ref_table), q(c.ref_column), action(c.on_delete));
}

std::string DdlDialect::create_table(const Table& t, const std::string& as) const {
  std::vector<std::string> defs, pk;
  bool has_auto = false;
  for(auto& c : t.columns)
    if(c.pk) pk.push_back(q(c.name)), has_auto |= c.auto_inc;
  if(has_auto && pk.size() > 1) throw Error("auto_increment cannot be part of a composite primary key");
  for(auto& c : t.columns) defs.push_back(column(c, true));
  if(!has_auto && !pk.empty()) {
    std::string s = "PRIMARY KEY (";
    for(std::size_t i = 0; i < pk.size(); ++i) s += (i ? ", " : "") + pk[i];
    defs.push_back(s + ")");
  }
  for(auto& c : t.columns)
    if(!c.ref_table.empty()) defs.push_back(fk(t.name, c));
  for(auto& c : t.columns)
    if(!check_expr(c).empty()) defs.push_back(check(t.name, c));
  std::string s = "CREATE TABLE " + q(as) + " (\n";
  for(std::size_t i = 0; i < defs.size(); ++i) s += (i ? ",\n  " : "  ") + defs[i];
  return s + "\n)";
}

std::string DdlDialect::drop_foreign_key(const std::string& table, const std::string& name) const {
  return "ALTER TABLE " + q(table) + " DROP CONSTRAINT " + q(name);
}

std::string DdlDialect::drop_index(const std::string& name, const std::string&) const {
  return "DROP INDEX " + q(name);
}

const DdlDialect& ddl_for(Dialect d) {
  static const SqliteDdl sqlite;
  static const PostgresDdl postgres;
  static const MysqlDdl mysql;
  if(d == Dialect::sqlite) return sqlite;
  if(d == Dialect::postgres) return postgres;
  return mysql;
}

} // namespace orm::migrate
