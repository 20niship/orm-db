// テスト対象の DB 一覧。SQLite は常に (ON なら) 対象。PostgreSQL は ORM_TEST_PG、
// MySQL/MariaDB は ORM_TEST_MYSQL_HOST か ORM_TEST_MYSQL_SOCKET があれば対象。
// 指定先のテーブルは削除されるので、テスト専用の DB を使うこと。
// ORM_TEST_REQUIRE_ALL を設定すると、有効な driver の接続先がない場合に失敗する (CI 用)。
#pragma once
#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "orm/db.hpp"
#ifdef ORM_WITH_SQLITE
#include "drv/sqlite/driver.hpp"
#endif
#ifdef ORM_WITH_POSTGRES
#include "drv/postgres/driver.hpp"
#endif
#ifdef ORM_WITH_MYSQL
#include "drv/mysql/driver.hpp"
#endif

namespace test {

struct Backend {
  const char* name;
  orm::Pool::Factory connect;
};

inline std::string env(const char* name, const char* fallback = "") {
  const char* v = std::getenv(name);
  return v ? v : fallback;
}

inline std::filesystem::path temp(const std::string& name) {
  const auto path = std::filesystem::temp_directory_path() / ("orm_test_" + name);
  std::filesystem::remove_all(path);
  return path;
}

inline std::vector<Backend> backends() {
  std::vector<Backend> out;
  [[maybe_unused]] const bool require = std::getenv("ORM_TEST_REQUIRE_ALL") != nullptr;
#ifdef ORM_WITH_SQLITE
  const auto file = (std::filesystem::temp_directory_path() / "orm_test.sqlite").string();
  out.push_back({"sqlite", [file] { return orm::sqlite(file); }});
#endif
#ifdef ORM_WITH_POSTGRES
  if(const auto url = env("ORM_TEST_PG"); !url.empty())
    out.push_back({"postgres", [url] { return orm::postgres(url); }});
  else if(require)
    FAIL("ORM_TEST_PG is not set");
#endif
#ifdef ORM_WITH_MYSQL
  const auto host = env("ORM_TEST_MYSQL_HOST"), socket = env("ORM_TEST_MYSQL_SOCKET");
  if(!host.empty() || !socket.empty()) {
    const orm::MysqlConfig config{.host = host.empty() ? "localhost" : host,
                                  .user = env("ORM_TEST_MYSQL_USER", env("USER").c_str()),
                                  .password = env("ORM_TEST_MYSQL_PASSWORD"),
                                  .database = "orm_test",
                                  .port = static_cast<unsigned>(std::stoul(env("ORM_TEST_MYSQL_PORT", "3306"))),
                                  .unix_socket = socket,
                                  .ssl_ca = {}};
    out.push_back({"mysql", [config] { return orm::mysql(config); }});
  } else if(require) {
    FAIL("ORM_TEST_MYSQL_HOST / ORM_TEST_MYSQL_SOCKET is not set");
  }
#endif
  return out;
}

inline void drop_tables(orm::Db& db, std::initializer_list<const char*> tables) {
  for(auto* t : tables) db.run("DROP TABLE IF EXISTS " + orm::quote_ident(db.dialect(), t));
}

} // namespace test
