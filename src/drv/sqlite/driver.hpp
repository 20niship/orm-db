#pragma once
#include <sqlite3.h>

#include "orm/core.hpp"

namespace orm {

class SqliteDriver final : public Driver {
public:
  explicit SqliteDriver(const std::string& path);
  ~SqliteDriver() override;
  SqliteDriver(const SqliteDriver&) = delete;
  SqliteDriver& operator=(const SqliteDriver&) = delete;

  Dialect dialect() const override { return Dialect::sqlite; }

  std::size_t max_params() const override { return static_cast<std::size_t>(sqlite3_limit(db_, SQLITE_LIMIT_VARIABLE_NUMBER, -1)); }

  Rows exec(std::string_view sql, std::span<const Value> params = {}) override;

private:
  struct Finalize {
    void operator()(sqlite3_stmt* s) const { sqlite3_finalize(s); }
  };
  using Stmt = std::unique_ptr<sqlite3_stmt, Finalize>;
  void check(int rc) const;
  [[noreturn]] void fail() const;
  sqlite3* db_ = nullptr;
};

std::unique_ptr<Driver> sqlite(const std::string& path);

} // namespace orm
