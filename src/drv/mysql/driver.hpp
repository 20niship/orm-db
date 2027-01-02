// MySQL / MariaDB (libmysqlclient または MariaDB Connector/C)。
#pragma once
#include <mysql.h>

#include <type_traits>

#include "orm/core.hpp"
#include "orm/stmt_cache.hpp"

namespace orm {

struct MysqlConfig {
  std::string host = "127.0.0.1", user, password, database;
  unsigned port = 3306;
  std::string unix_socket;
  std::string ssl_ca; // 指定すると TLS 必須 + サーバー証明書を検証
};

class MysqlDriver final : public Driver {
public:
  explicit MysqlDriver(const MysqlConfig& config);
  ~MysqlDriver() override;
  MysqlDriver(const MysqlDriver&) = delete;
  MysqlDriver& operator=(const MysqlDriver&) = delete;

  Dialect dialect() const override { return Dialect::mysql; }
  bool ok() const override { return !broken_; }
  bool upsert_row_alias() const override { return !mariadb_ && mysql_get_server_version(conn_) >= 80019; }

  bool tx_active() const override { return !rolled_back_; }
  // autocommit を切った接続も、次の文から transaction になるので含める。
  bool tx_open() const override { return (conn_->server_status & SERVER_STATUS_IN_TRANS) || !(conn_->server_status & SERVER_STATUS_AUTOCOMMIT); }
  // MySQL は SELECT だけ、MariaDB はすべての文に効く。
  void set_statement_timeout(std::chrono::milliseconds timeout) override;

  void set_statement_cache(std::size_t capacity) override { cache_.set_capacity(capacity); }

  Rows exec(std::string_view sql, std::span<const Value> params = {}) override;
  Rows exec_each(std::string_view sql, std::span<const Value> params, const RowSink& sink) override;

private:
  using Flag = std::remove_pointer_t<decltype(MYSQL_BIND::is_null)>; // my_bool または bool
  using Result = std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)>;

  [[noreturn]] void fail(const char* msg, unsigned code);

  static Value decode(const MYSQL_FIELD& f, std::string s);

  Rows plain(std::string_view sql, const RowSink& sink);

  Rows prepared(std::string_view sql, std::span<const Value> params, const RowSink& sink);

  using Stmt = std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)>;

  MYSQL* conn_;
  detail::StmtCache<Stmt> cache_;
  bool broken_ = false, mariadb_ = false, rolled_back_ = false;
};

std::unique_ptr<Driver> mysql(const MysqlConfig& config);

} // namespace orm
