#include "drv/sqlite/ddl.hpp"

namespace orm::migrate {

std::string SqliteDdl::type(const Column& c) const {
  switch(c.type) {
    case Type::boolean:
    case Type::int32:
    case Type::int64:
    case Type::decimal: return "INTEGER"; // Decimal は 10^scale 倍の整数
    case Type::real: return "REAL";
    case Type::blob: return "BLOB";
    case Type::text: return c.max_len ? varchar(c) : "TEXT";
    default: return "TEXT";
  }
}

std::string SqliteDdl::column(const Column& c, bool inline_pk) const {
  if(c.auto_inc) return q(c.name) + " " + type(c) + " PRIMARY KEY AUTOINCREMENT";
  return DdlDialect::column(c, inline_pk);
}

std::string SqliteDdl::check_expr(const Column& c) const {
  // PostgreSQL と MySQL は型が JSON を検証する。古い SQLite は json_valid(NULL) が 0 になる。
  if(c.type == Type::json) return q(c.name) + " IS NULL OR json_valid(" + q(c.name) + ")";
  return DdlDialect::check_expr(c);
}

} // namespace orm::migrate
