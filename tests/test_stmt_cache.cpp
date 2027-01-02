// prepared statement の再利用。引数のある文だけが対象。
#include "test_util.hpp"

struct Node {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^Node::id)]] std::int64_t parent;
};

namespace {

std::int64_t number(const orm::Value& v) {
  return std::get<std::int64_t>(v);
}

void setup(orm::Db& db) {
  test::drop_tables(db, {"stmt_cache"});
  db.query("CREATE TABLE stmt_cache (id INTEGER PRIMARY KEY, n INTEGER)");
  db.query("INSERT INTO stmt_cache VALUES (?, ?)", 1, 10);
}

} // namespace

TEST_CASE("prepared statement: 容量を超えて追い出しても、無効にしても、結果は同じ") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      setup(db);
      for(const std::size_t capacity : {2, 0, 64}) {
        db.set_statement_cache(capacity);
        for(int round = 0; round < 3; ++round)
          for(int i = 0; i < 5; ++i) {
            const auto r = db.query(orm::unsafe_sql("SELECT n + " + std::to_string(i) + " FROM stmt_cache WHERE id = ?"), 1);
            REQUIRE(r.rows.size() == 1);
            CHECK(number(r.rows[0][0]) == 10 + i);
          }
      }
    }
  }
}

TEST_CASE("prepared statement: 失敗した文の後も同じ SQL を実行できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      setup(db);
      const orm::Sql insert = "INSERT INTO stmt_cache VALUES (?, ?)";
      CHECK_THROWS_AS(db.query(insert, 1, 11), orm::UniqueViolation);
      CHECK(db.query(insert, 2, 20).affected == 1);
      CHECK_THROWS_AS(db.query(insert, 2, 21), orm::UniqueViolation);
      CHECK(db.query(insert, 3, 30).affected == 1);
      CHECK_THROWS_AS(db.query(insert, 4), orm::Error); // 引数の数が違う
      CHECK(db.query(insert, 4, 40).affected == 1);
    }
  }
}

TEST_CASE("prepared statement: 列を増やした後は、新しい列も返る") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      setup(db);
      const orm::Sql select = "SELECT * FROM stmt_cache WHERE id = ?";
      CHECK(db.query(select, 1).columns.size() == 2);
      db.query("ALTER TABLE stmt_cache ADD COLUMN extra INTEGER");
      const auto r = db.query(select, 1);
      REQUIRE(r.columns.size() == 3);
      REQUIRE(r.rows.size() == 1);
      CHECK(r.rows[0].size() == 3);
    }
  }
}

TEST_CASE("prepared statement: rollback の後と、server 側で解放した後も実行できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      setup(db);
      const orm::Sql select = "SELECT n FROM stmt_cache WHERE id = ?";
      CHECK_THROWS(db.transaction([&] {
        CHECK(db.query(select, 1).rows.size() == 1);
        throw orm::Error("rollback");
      }));
      CHECK(db.query(select, 1).rows.size() == 1);
      if(db.dialect() == orm::Dialect::postgres) {
        db.query("DEALLOCATE ALL");
        CHECK(db.query(select, 1).rows.size() == 1);
        db.query("DISCARD ALL");
        CHECK(db.query(select, 1).rows.size() == 1);
        CHECK(number(db.query("select count(*) FROM pg_prepared_statements WHERE name LIKE 'orm\\_s%'").rows[0][0]) == 1);
        // DO の中の解放は command tag に出ないので、26000 を受けてやり直す。
        db.query("DO $$ BEGIN EXECUTE 'DEALLOCATE ALL'; END $$");
        CHECK(db.query(select, 1).rows.size() == 1);
      }
    }
  }
}

#ifdef ORM_WITH_POSTGRES
TEST_CASE("prepared statement: PostgreSQL では引数のある文だけを、容量まで server に残す") {
  const auto url = test::env("ORM_TEST_PG");
  if(url.empty()) return;
  orm::Db db(orm::postgres(url));
  setup(db);
  const auto count = [&] { return number(db.query("select count(*) FROM pg_prepared_statements").rows[0][0]); };
  db.set_statement_cache(2);
  CHECK(count() == 0);
  for(int i = 0; i < 5; ++i) db.query(orm::unsafe_sql("SELECT n + " + std::to_string(i) + " FROM stmt_cache WHERE id = ?"), 1);
  CHECK(count() == 2);
  db.set_statement_cache(0);
  CHECK(count() == 0);
}
#endif

#ifdef ORM_WITH_POSTGRES
TEST_CASE("prepared statement: PostgreSQL は procedure の中のエラーで二重に実行しない") {
  const auto url = test::env("ORM_TEST_PG");
  if(url.empty()) return;
  orm::Db db(orm::postgres(url));
  setup(db);
  db.query("CREATE OR REPLACE PROCEDURE stmt_cache_p(x int) LANGUAGE plpgsql AS $$ BEGIN "
           "INSERT INTO stmt_cache VALUES (x + (SELECT count(*) FROM stmt_cache), 0); COMMIT; RAISE feature_not_supported; END $$");
  for(int i = 0; i < 2; ++i) CHECK_THROWS_AS(db.query("CALL stmt_cache_p(?)", 100), orm::Error);
  CHECK(number(db.query("SELECT count(*) FROM stmt_cache").rows[0][0]) == 3);
  db.query("DROP PROCEDURE stmt_cache_p");
}

TEST_CASE("prepared statement: PostgreSQL は列の型を変えた後、次の実行から成功する") {
  const auto url = test::env("ORM_TEST_PG");
  if(url.empty()) return;
  orm::Db db(orm::postgres(url));
  setup(db);
  const orm::Sql select = "SELECT n FROM stmt_cache WHERE id = ?";
  CHECK(db.query(select, 1).rows.size() == 1);
  db.query("ALTER TABLE stmt_cache ALTER COLUMN id TYPE bigint");
  CHECK_THROWS(db.query(select, std::int64_t{5000000000}));
  CHECK(db.query(select, std::int64_t{5000000000}).rows.empty());
}

TEST_CASE("prepared statement: PostgreSQL は捨てた文を transaction の外で解放する") {
  const auto url = test::env("ORM_TEST_PG");
  if(url.empty()) return;
  orm::Db db(orm::postgres(url));
  setup(db);
  const auto count = [&] { return number(db.query("select count(*) FROM pg_prepared_statements").rows[0][0]); };
  db.set_statement_cache(1);
  const orm::Sql first = "SELECT n FROM stmt_cache WHERE id = ?", second = "SELECT id FROM stmt_cache WHERE id = ?";
  // 個別の解放を含む transaction で追い出しても、transaction は壊れない。
  db.query(first, 1);
  db.transaction([&] {
    db.query("DO $$ BEGIN EXECUTE 'DEALLOCATE ALL'; END $$");
    CHECK(db.query(second, 1).rows.size() == 1);
  });
  for(int i = 0; i < 3; ++i) db.query("DISCARD PLANS");
  db.query(first, 1);
  CHECK(count() == 1);
}
#endif

#ifdef ORM_WITH_MYSQL
TEST_CASE("prepared statement: MySQL は結果を返す CALL の後も接続を使える") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      if(db.dialect() != orm::Dialect::mysql) continue;
      db.query("DROP PROCEDURE IF EXISTS stmt_cache_p");
      db.query("CREATE PROCEDURE stmt_cache_p(IN x int) SELECT x AS x");
      for(int i = 0; i < 3; ++i) {
        CHECK(db.query("CALL stmt_cache_p(?)", i).rows.size() == 1);
        CHECK(db.query("SELECT 2").rows.size() == 1);
      }
      db.query("DROP PROCEDURE stmt_cache_p");
    }
  }
}
#endif

TEST_CASE("exec_each: 途中の例外の後も接続を使え、on_query は行数を数える") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      setup(db);
      db.query("INSERT INTO stmt_cache VALUES (?, ?)", 2, 20);
      const std::vector<orm::Value> params{std::int64_t{0}};
      for(const char* sql : {"SELECT n FROM stmt_cache WHERE id > ?", "SELECT n FROM stmt_cache"}) {
        const std::span<const orm::Value> bound(params.data(), std::string_view(sql).contains('?') ? 1 : 0);
        int calls = 0;
        CHECK_THROWS_AS(db.driver().exec_each(sql, bound,
                                              [&](std::vector<orm::Value>&) {
                                                ++calls;
                                                throw orm::Error("stop");
                                              }),
                        orm::Error);
        CHECK(calls == 1);
        CHECK(db.driver().exec(sql, bound).rows.size() == 2);
      }
      std::int64_t rows = 0;
      db.on_query = [&](const orm::QueryEvent& e) { rows = e.rows; };
      orm::Frag f;
      f.add("SELECT n FROM stmt_cache");
      int seen = 0;
      db.run_each(f, [&](std::vector<orm::Value>&) { ++seen; });
      CHECK(seen == 2);
      CHECK(rows == 2);
    }
  }
}

TEST_CASE("exec_each: sink の中で同じ接続を使っても、外側の行は欠けない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      setup(db);
      db.query("INSERT INTO stmt_cache VALUES (?, ?)", 2, 20);
      db.query("INSERT INTO stmt_cache VALUES (?, ?)", 3, 30);
      const std::string outer = "SELECT n FROM stmt_cache WHERE id > ? ORDER BY id";
      const std::vector<orm::Value> params{std::int64_t{0}};
      for(const std::size_t capacity : {std::size_t{64}, std::size_t{1}}) {
        db.set_statement_cache(capacity);
        for(int round = 0; round < 2; ++round) {
          std::vector<std::int64_t> seen;
          db.driver().exec_each(outer, params, [&](std::vector<orm::Value>& row) {
            seen.push_back(number(row[0]));
            CHECK(db.driver().exec(outer, params).rows.size() == 3);
            CHECK(db.query("SELECT id FROM stmt_cache WHERE n = ?", 10).rows.size() == 1);
            db.set_statement_cache(capacity);
          });
          CHECK(seen == std::vector<std::int64_t>{10, 20, 30});
        }
      }
    }
  }
}

#ifdef ORM_WITH_SQLITE
TEST_CASE("exec_each: sink の時間は SQLite の statement timeout に含めない") {
  orm::Db db(orm::sqlite(":memory:"));
  db.set_statement_timeout(std::chrono::milliseconds(200));
  int seen = 0;
  db.driver().exec_each("WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c WHERE x < 20000) SELECT x FROM c", {}, [&](std::vector<orm::Value>&) {
    if(++seen == 1) std::this_thread::sleep_for(std::chrono::milliseconds(300));
  });
  CHECK(seen == 20000);
}
#endif

#ifdef ORM_WITH_POSTGRES
TEST_CASE("PostgreSQL: binary で受け取る値は、text で受け取る値と同じ") {
  const auto url = test::env("ORM_TEST_PG");
  if(url.empty()) return;
  orm::Db db(orm::postgres(url));
  test::drop_tables(db, {"stmt_cache"});
  db.query("CREATE TABLE stmt_cache (a int2, b int4, c int8, d float8, e bool, f text, g varchar(10), h char(4), i bytea, j json, k jsonb)");
  db.query("INSERT INTO stmt_cache VALUES (-32768, -2147483648, -9223372036854775808, 0.1, true, 'あ', 'v', 'x', '\\x00ff10', '{\"a\": 1}', '{\"b\": 2}')");
  db.query("INSERT INTO stmt_cache VALUES (32767, 2147483647, 9223372036854775807, '-Infinity', false, '', '', '', '', '[]', '[]')");
  db.query("INSERT INTO stmt_cache DEFAULT VALUES");
  const orm::Sql select = "SELECT * FROM stmt_cache ORDER BY a";
  db.set_statement_cache(0);
  const auto text = db.query(select);
  db.set_statement_cache(64);
  const auto binary = db.query(select);
  REQUIRE(binary.rows.size() == 3);
  CHECK(binary.rows == text.rows);
}
#endif

#ifdef ORM_WITH_POSTGRES
TEST_CASE("PostgreSQL: 列を増やした後の transaction 内の SELECT と、'now' を含む SELECT") {
  const auto url = test::env("ORM_TEST_PG");
  if(url.empty()) return;
  orm::Db db(orm::postgres(url));
  setup(db);
  const orm::Sql select = "SELECT * FROM stmt_cache";
  CHECK(db.query(select).columns.size() == 2);
  db.query("ALTER TABLE stmt_cache ADD COLUMN extra int");
  db.transaction([&] { CHECK(db.query(select).columns.size() == 3); });
  const orm::Sql now = "SELECT 'NOW'::timestamptz::text";
  const auto first = db.query(now).rows;
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK(db.query(now).rows != first);
}
#endif

#ifdef ORM_WITH_MYSQL
TEST_CASE("MySQL: SELECT で受け取る値は、型と長さによらず同じ") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      if(db.dialect() != orm::Dialect::mysql) continue;
      test::drop_tables(db, {"stmt_cache"});
      db.query("CREATE TABLE stmt_cache (a tinyint, b bigint, c float, d double, e text, f blob)");
      for(const std::size_t n : {127u, 128u, 129u, 5000u}) {
        db.query("DELETE FROM stmt_cache");
        const std::string text(n, 'x');
        db.query("INSERT INTO stmt_cache VALUES (-128, -9223372036854775807, 1.1, 0.1, ?, ?)", text, orm::Blob(n, std::byte{7}));
        const auto row = db.query("SELECT * FROM stmt_cache").rows.at(0);
        CHECK(row == std::vector<orm::Value>{std::int64_t{-128}, std::int64_t{-9223372036854775807}, 1.1, 0.1, text, orm::Blob(n, std::byte{7})});
      }
    }
  }
}
#endif

TEST_CASE("insert_many: 自己参照の FK は、後の行を参照できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      if(db.dialect() == orm::Dialect::mysql) continue; // 行ごとに検査する
      test::drop_tables(db, {"Node"});
      db.query("CREATE TABLE \"Node\" (id bigint PRIMARY KEY, parent bigint REFERENCES \"Node\" (id))");
      std::vector<Node> rows;
      for(int i = 1; i <= 1500; ++i) rows.push_back({i, 1500});
      db.insert_many(rows);
      CHECK(db.from<Node>().count() == 1500);
      test::drop_tables(db, {"Node"});
    }
  }
}
