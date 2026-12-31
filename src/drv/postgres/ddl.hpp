#pragma once
#include "orm/migrate/ddl.hpp"

namespace orm::migrate {

class PostgresDdl : public DdlDialect {
public:
  Dialect dialect() const override { return Dialect::postgres; }
  std::string type(const Column& c) const override;
  std::string column(const Column& c, bool inline_pk) const override;
  void alter_column(const std::string& table, const Column& old, const Column& now, std::vector<std::string>& out) const override;
  void drop_primary_key(const std::string& table, std::vector<std::string>& out) const override;
  void add_primary_key(const std::string& table, const std::string& columns, std::vector<std::string>& out) const override;
  void drop_identity(const std::string& table, const std::string& column, std::vector<std::string>& out) const override;
  void add_identity(const std::string& table, const std::string& column, std::vector<std::string>& out) const override;
};

} // namespace orm::migrate
