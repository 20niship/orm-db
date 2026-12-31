#pragma once
#include <libpq-fe.h>

#include "orm/core.hpp"

namespace orm {

class PostgresDriver final : public Driver {
public:
  // conninfo は libpq の URI / key=value。本番では sslmode=verify-full を付ける。
  explicit PostgresDriver(const std::string& conninfo);
  ~PostgresDriver() override;
  PostgresDriver(const PostgresDriver&) = delete;
  PostgresDriver& operator=(const PostgresDriver&) = delete;

  Dialect dialect() const override { return Dialect::postgres; }
  bool ok() const override { return PQstatus(conn_) == CONNECTION_OK; }
  bool tx_open() const override { return PQtransactionStatus(conn_) != PQTRANS_IDLE; }

  void set_statement_timeout(std::chrono::milliseconds timeout) override { exec("SET statement_timeout = " + std::to_string(timeout.count())); }

  Rows exec(std::string_view sql, std::span<const Value> params = {}) override;

private:
  static Value decode(const PGresult* res, int r, int c);
  PGconn* conn_;
};

std::unique_ptr<Driver> postgres(const std::string& conninfo);

} // namespace orm
