#pragma once
#include <libpq-fe.h>

#include "orm/core.hpp"
#include "orm/stmt_cache.hpp"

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

  // PgBouncer の transaction pooling (1.21 より前) を挟むときは 0 にする。
  void set_statement_cache(std::size_t capacity) override { cache_.set_capacity(capacity); }

  Rows exec(std::string_view sql, std::span<const Value> params = {}) override;
  Rows exec_each(std::string_view sql, std::span<const Value> params, const RowSink& sink) override;

private:
  void flush_discarded();
  bool binary_result(const std::string& name) const;
  static Value decode_binary(const char* s, int length, Oid type);
  static Value decode(const PGresult* res, int r, int c, Oid type, bool binary);
  // server 側の名前を持つ。破棄した名前は、transaction の外で DEALLOCATE する。
  struct Deallocate {
    PostgresDriver* self;
    void operator()(std::string* name) const;
  };
  using Stmt = std::unique_ptr<std::string, Deallocate>;
  struct Prepared {
    Stmt name;
    bool binary; // 結果を binary で受け取る
  };

  PGconn* conn_;
  bool forgetting_ = false; // server 側で解放済みなら DEALLOCATE を送らない
  std::uint64_t next_name_ = 0;
  std::vector<std::string> discarded_; // cache_ の破棄で追加するので、cache_ より先に宣言する
  detail::StmtCache<Prepared> cache_;
};

std::unique_ptr<Driver> postgres(const std::string& conninfo);

} // namespace orm
