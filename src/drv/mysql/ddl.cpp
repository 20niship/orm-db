#include "drv/mysql/ddl.hpp"

#include <algorithm>
#include <format>

namespace orm::migrate {

std::string MysqlDdl::type(const Column& c) const {
  switch(c.type) {
    case Type::boolean: return "BOOLEAN";
    case Type::int32: return "INT";
    case Type::int64: return "BIGINT";
    case Type::real: return "DOUBLE";
    case Type::blob: return "LONGBLOB";
    case Type::timestamptz:
    case Type::timestamp: return "DATETIME(6)";
    case Type::date: return "DATE";
    case Type::time: return "TIME(6)";
    // MySQL の比較は大文字小文字を区別しないので、他の DB に合わせて binary にする。
    case Type::enumeration: return "VARCHAR(255) CHARACTER SET utf8mb4 COLLATE utf8mb4_bin";
    case Type::decimal: return std::format("DECIMAL({}, {})", c.precision, c.scale);
    case Type::uuid: return "CHAR(36)";
    case Type::json: return "JSON";
    case Type::text: break;
  }
  if(c.max_len) return varchar(c);
  // MySQL は TEXT に index/DEFAULT を付けられない。
  const bool keyed = c.pk || c.unique || c.index || c.composite || !c.ref_table.empty() || !c.def.empty();
  return keyed ? "VARCHAR(255)" : "LONGTEXT";
}

std::string MysqlDdl::column(const Column& c, bool inline_pk) const {
  std::string s = DdlDialect::column(c, inline_pk);
  if(c.auto_inc) s += inline_pk ? " AUTO_INCREMENT PRIMARY KEY" : " AUTO_INCREMENT";
  return s;
}

// MySQL は長い名前を拒否する。DDL は rollback できないので、生成の時点で止める。
void MysqlDdl::check_name_length(const std::string& name) const {
  const auto chars = std::ranges::count_if(name, [](char c) { return (c & 0xC0) != 0x80; });
  if(chars > 64) throw Error("identifier is longer than 64 characters (MySQL): " + name);
}

std::string MysqlDdl::drop_foreign_key(const std::string& table, const std::string& name) const {
  return "ALTER TABLE " + q(table) + " DROP FOREIGN KEY " + q(name);
}

std::string MysqlDdl::drop_index(const std::string& name, const std::string& table) const {
  return "DROP INDEX " + q(name) + " ON " + q(table);
}

void MysqlDdl::alter_column(const std::string& table, const Column&, const Column& now, std::vector<std::string>& out) const {
  out.push_back("ALTER TABLE " + q(table) + " MODIFY COLUMN " + column(now, false));
}

} // namespace orm::migrate
