#pragma once
#include "orm/migrate/ddl.hpp"

namespace orm::migrate {

class SqliteDdl : public DdlDialect {
public:
  Dialect dialect() const override { return Dialect::sqlite; }
  std::string type(const Column& c) const override;
  std::string column(const Column& c, bool inline_pk) const override;
  std::string check_expr(const Column& c) const override;
  bool rebuilds() const override { return true; }
};

} // namespace orm::migrate
