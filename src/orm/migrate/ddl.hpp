// DB ごとの DDL の違い。実装は src/drv/*/ddl にあり、DB の client library に依存しないので常にビルドする。
#pragma once
#include <string>
#include <string_view>
#include <vector>

#include "orm/schema.hpp"

namespace orm::migrate {

class DdlDialect {
public:
  virtual ~DdlDialect() = default;
  virtual Dialect dialect() const = 0;
  std::string q(std::string_view s) const { return quote_ident(dialect(), s); }

  virtual std::string type(const Column& c) const = 0;
  virtual std::string column(const Column& c, bool inline_pk) const;
  // 列の CHECK の条件式。不要なら空。
  virtual std::string check_expr(const Column& c) const;
  std::string check(const std::string& table, const Column& c) const;
  std::string fk(const std::string& table, const Column& c) const;
  std::string create_table(const Table& t, const std::string& as) const;
  // 名前が長すぎる場合は例外。
  virtual void check_name_length(const std::string&) const {}

  // 列定義や制約を ALTER できず、テーブルの作り直しが必要。制約名も使わない。
  virtual bool rebuilds() const { return false; }
  // FK を持つ側の index を DB が使うので、その削除には FK の付け直しが必要。
  virtual bool fk_uses_child_index() const { return false; }
  virtual std::string drop_foreign_key(const std::string& table, const std::string& name) const;
  virtual std::string drop_index(const std::string& name, const std::string& table) const;
  // 型、NULL、DEFAULT のいずれかが変わる列の ALTER を out に足す。
  virtual void alter_column(const std::string&, const Column&, const Column&, std::vector<std::string>&) const {}

  // 主キーの付け外し。SQLite はテーブルを作り直し、MySQL は列の変更と 1 文にするので使わない。
  virtual void drop_primary_key(const std::string&, std::vector<std::string>&) const {}
  virtual void add_primary_key(const std::string&, const std::string& /* columns */, std::vector<std::string>&) const {}
  virtual void drop_identity(const std::string&, const std::string& /* column */, std::vector<std::string>&) const {}
  virtual void add_identity(const std::string&, const std::string& /* column */, std::vector<std::string>&) const {}

  static std::string fk_name(const std::string& table, const Column& c) { return "fk_" + table + "_" + c.name; }
  static std::string check_name(const std::string& table, const Column& c) { return "ck_" + table + "_" + c.name; }

protected:
  // NOT NULL と DEFAULT。
  static std::string constraints(const Column& c);
  // max_length のない文字列、enum、json などの共通部分。
  static std::string varchar(const Column& c);
};

// 方言の実装は状態を持たないので、共有のインスタンスを返す。
const DdlDialect& ddl_for(Dialect d);

} // namespace orm::migrate
