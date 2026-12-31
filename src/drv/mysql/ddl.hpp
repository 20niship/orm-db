#pragma once
#include "orm/migrate/ddl.hpp"

namespace orm::migrate {

class MysqlDdl : public DdlDialect {
public:
  Dialect dialect() const override { return Dialect::mysql; }
  std::string type(const Column& c) const override;
  std::string column(const Column& c, bool inline_pk) const override;
  void check_name_length(const std::string& name) const override;
  bool fk_uses_child_index() const override { return true; }
  std::string drop_foreign_key(const std::string& table, const std::string& name) const override;
  std::string drop_index(const std::string& name, const std::string& table) const override;
  void alter_column(const std::string& table, const Column& old, const Column& now, std::vector<std::string>& out) const override;
};

} // namespace orm::migrate
