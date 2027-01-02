#pragma once
#include <sqlite3.h>

#include "orm/core.hpp"
#include "orm/stmt_cache.hpp"

namespace orm {

class SqliteDriver final : public Driver {
public:
  explicit SqliteDriver(const std::string& path);
  ~SqliteDriver() override;
  SqliteDriver(const SqliteDriver&) = delete;
  SqliteDriver& operator=(const SqliteDriver&) = delete;

  Dialect dialect() const override { return Dialect::sqlite; }

  std::size_t max_params() const override { return static_cast<std::size_t>(sqlite3_limit(db_, SQLITE_LIMIT_VARIABLE_NUMBER, -1)); }

  bool tx_active() const override { return !sqlite3_get_autocommit(db_); }
  bool tx_open() const override { return !sqlite3_get_autocommit(db_); }
  void set_statement_timeout(std::chrono::milliseconds timeout) override;

  void set_statement_cache(std::size_t capacity) override { cache_.set_capacity(capacity); }

  Rows exec(std::string_view sql, std::span<const Value> params = {}) override;
  Rows exec_each(std::string_view sql, std::span<const Value> params, const RowSink& sink) override;

private:
  struct Finalize {
    void operator()(sqlite3_stmt* s) const { sqlite3_finalize(s); }
  };
  using Stmt = std::unique_ptr<sqlite3_stmt, Finalize>;
  // 1 文だけを prepare する。
  Stmt prepare(std::string_view sql, unsigned flags);
  void check(int rc) const;
  [[noreturn]] void fail() const;
  sqlite3* db_ = nullptr;
  std::chrono::milliseconds timeout_{0};
  std::chrono::steady_clock::time_point deadline_;
  detail::StmtCache<Stmt> cache_;
};

std::unique_ptr<Driver> sqlite(const std::string& path);

} // namespace orm
