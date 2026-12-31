// テスト戦略の T-16、T-19〜T-22。T-17 は test_rollback.cpp、T-18 は test_primary_key.cpp。
#include <fstream>
#include <latch>
#include <thread>

#include "orm/pool.hpp"
#include "test_catalog.hpp"
#include "test_fixture_models.hpp"

using orm::col;
using namespace std::chrono_literals;

namespace {

const std::initializer_list<const char*> fixture_tables = {"ArticleLabel", "Article", "Label", "Account"};

orm::Schema fixture_schema() {
  return orm::schema_of<fx::Account, fx::Article, fx::Label, fx::ArticleLabel>();
}

namespace steps {
struct One {
  [[= orm::primary_key]] std::int64_t id;
};
struct Two {
  [[= orm::primary_key]] std::int64_t id;
};
struct[[= orm::table("One")]] OneWithNote {
  [[= orm::primary_key]] std::int64_t id;
  std::optional<std::string> note;
};
} // namespace steps

void append_broken_statement(const std::filesystem::path& file) {
  std::ofstream(file, std::ios::app) << "\n--> statement-breakpoint\nTHIS IS NOT SQL\n";
}

std::string history(orm::Db& db) {
  std::string out;
  for(auto& row : db.run("SELECT name, applied FROM _orm_migrations ORDER BY name").rows) out += test::text_of(row[0]) + "=" + test::text_of(row[1]) + " ";
  return out;
}

// 別の接続から見て、migration の lock が残っていないか。
void check_unlocked(const test::Backend& backend, orm::Db& used) {
  orm::Db other(backend.connect());
  switch(other.dialect()) {
    case orm::Dialect::sqlite:
      other.transaction([] {}); // BEGIN IMMEDIATE
      CHECK(test::scalar(used, "PRAGMA foreign_keys") == 1);
      break;
    case orm::Dialect::postgres: CHECK(test::scalar(other, "SELECT COUNT(*) FROM pg_locks WHERE locktype = 'advisory' AND objid = 727274") == 0); break;
    case orm::Dialect::mysql:
      CHECK(test::scalar(other, "SELECT IS_FREE_LOCK(CONCAT('orm_migrate:', DATABASE()))") == 1);
      CHECK_FALSE(test::text_of(used.run("SELECT @@SESSION.sql_mode").rows.at(0).at(0)).contains("NO_AUTO_VALUE_ON_ZERO"));
      break;
  }
  CHECK_FALSE(used.in_transaction());
}

} // namespace

TEST_CASE("T-16: 全型、制約、index を持つスキーマを適用した後の差分は空で、戻して適用し直せる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "idempotent", fixture_tables);
      m.step("init", fixture_schema()); // 直後の generate が空であることも確かめる
      CHECK(orm::migrate::apply(db, m.dir).empty());
      const auto state = test::catalog(db, fixture_tables);
      CHECK(orm::migrate::rollback(db, m.dir, true) == "0001_init");
      CHECK(test::catalog(db, fixture_tables).empty());
      CHECK(orm::migrate::apply(db, m.dir).size() == 1);
      CHECK(test::catalog(db, fixture_tables) == state);
    }
  }
}

TEST_CASE("T-19: 途中で失敗した apply と rollback は、戻すか記録して止め、lock を残さない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      for(const bool down : {false, true}) {
        CAPTURE(down);
        orm::Db db(backend.connect());
        test::Migrations m(db, "halfway", {"One", "Two"});
        m.step("a", orm::schema_of<steps::One>());
        db.insert(steps::One{1});
        REQUIRE(orm::migrate::generate(m.dir, "b", orm::schema_of<steps::OneWithNote, steps::Two>(), db.dialect()).has_value());
        const auto before = test::catalog(db, {"One", "Two"});
        if(down) REQUIRE(orm::migrate::apply(db, m.dir).size() == 1);
        const auto state = test::catalog(db, {"One", "Two"});
        append_broken_statement(m.dir / "0002_b" / (down ? "down.sql" : "up.sql"));

        const auto run = [&] {
          if(down)
            orm::migrate::rollback(db, m.dir, true);
          else
            orm::migrate::apply(db, m.dir);
        };
        CHECK_THROWS_AS(run(), orm::Error);
        check_unlocked(backend, db);
        CHECK(db.from<steps::One>().count() == 1);
        if(db.dialect() == orm::Dialect::mysql) {
          CHECK(history(db) == "0001_a=1 0002_b=0 ");
          CHECK_THROWS_WITH_AS(orm::migrate::apply(db, m.dir), doctest::Contains("halfway"), orm::Error);
          CHECK_THROWS_WITH_AS(orm::migrate::rollback(db, m.dir, true), doctest::Contains("halfway"), orm::Error);
        } else {
          CHECK(test::catalog(db, {"One", "Two"}) == state);
          CHECK(history(db) == (down ? "0001_a=1 0002_b=1 " : "0001_a=1 "));
          if(!down) CHECK(state == before);
        }
      }
    }
  }
}

TEST_CASE("T-19: 他の接続が lock している間の apply は、何も変えずに失敗する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect()), other(backend.connect());
      // MySQL の lock 待ちは 30 秒なので、ここでは確かめない。
      if(db.dialect() == orm::Dialect::mysql) continue;
      test::Migrations m(db, "locked", {"One"});
      REQUIRE(orm::migrate::generate(m.dir, "a", orm::schema_of<steps::One>(), db.dialect()).has_value());
      if(db.dialect() == orm::Dialect::sqlite) {
        other.transaction([&] { CHECK_THROWS_AS(orm::migrate::apply(db, m.dir), orm::SerializationFailure); });
      } else {
        other.run("SELECT pg_advisory_lock(727274)");
        db.set_statement_timeout(300ms);
        CHECK_THROWS_AS(orm::migrate::apply(db, m.dir), orm::Error);
        db.set_statement_timeout(0ms);
        other.run("SELECT pg_advisory_unlock(727274)");
      }
      CHECK(test::catalog(db, {"One"}).empty());
      CHECK(orm::migrate::apply(db, m.dir).size() == 1);
    }
  }
}

TEST_CASE("T-20: 2 接続が同時に apply しても、各 migration は 1 回だけ実行される") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      for(int round = 0; round < 5; ++round) {
        CAPTURE(round);
        orm::Db db(backend.connect()), other(backend.connect());
        test::Migrations m(db, "concurrent", {"One", "Two"});
        REQUIRE(orm::migrate::generate(m.dir, "a", orm::schema_of<steps::One>(), db.dialect()).has_value());
        REQUIRE(orm::migrate::generate(m.dir, "b", orm::schema_of<steps::One, steps::Two>(), db.dialect()).has_value());
        REQUIRE(orm::migrate::generate(m.dir, "c", orm::schema_of<steps::OneWithNote, steps::Two>(), db.dialect()).has_value());

        std::latch start(2);
        std::vector<std::string> done[2];
        std::string errors[2];
        const auto run = [&](orm::Db& connection, int i) {
          start.arrive_and_wait();
          try {
            done[i] = orm::migrate::apply(connection, m.dir);
          } catch(const std::exception& e) {
            errors[i] = e.what();
          }
        };
        {
          std::jthread second([&] { run(other, 1); });
          run(db, 0);
        }
        CHECK(errors[0] == "");
        CHECK(errors[1] == "");
        CHECK(done[0].size() + done[1].size() == 3);
        CHECK(history(db) == "0001_a=1 0002_b=1 0003_c=1 ");
      }
    }
  }
}

TEST_CASE("T-21: 旧版で作った migrations を適用し、続きを生成できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "compat", fixture_tables);
      std::filesystem::copy(std::filesystem::path(ORM_TEST_FIXTURES) / "migrations" / backend.name, m.dir, std::filesystem::copy_options::recursive);
      CHECK(orm::migrate::apply(db, m.dir) == std::vector<std::string>{"0001_init"});
      CHECK_FALSE(orm::migrate::generate(m.dir, "same", fixture_schema(), db.dialect()).has_value());
      db.insert(fx::Label{1, "kept"});

      auto next = fixture_schema();
      for(auto& t : next)
        if(t.name == "Label") {
          orm::Column color;
          color.name = "color";
          color.type = orm::Type::text;
          color.nullable = true;
          t.columns.push_back(color);
        }
      m.step("color", next);
      CHECK(db.from<fx::Label>().count() == 1);
      CHECK(orm::migrate::rollback(db, m.dir, true) == "0002_color");
      CHECK(db.from<fx::Label>().first()->name == "kept");
      // 旧版の migration には down.sql がない。
      CHECK_THROWS_WITH_AS(orm::migrate::rollback(db, m.dir, true), doctest::Contains("down.sql not found"), orm::Error);
      CHECK(db.from<fx::Label>().count() == 1);
    }
  }
}

namespace {
// DML の権限だけを持つユーザーの接続。用意がなければ nullptr (ORM_TEST_REQUIRE_ALL では失敗)。
std::unique_ptr<orm::Driver> restricted([[maybe_unused]] orm::Dialect d) {
#ifdef ORM_WITH_POSTGRES
  if(d == orm::Dialect::postgres)
    if(const auto url = test::env("ORM_TEST_PG_DML"); !url.empty()) return orm::postgres(url);
#endif
#ifdef ORM_WITH_MYSQL
  if(d == orm::Dialect::mysql)
    if(const auto user = test::env("ORM_TEST_MYSQL_DML_USER"); !user.empty())
      return orm::mysql({.host = test::env("ORM_TEST_MYSQL_HOST", "localhost"),
                         .user = user,
                         .password = test::env("ORM_TEST_MYSQL_DML_PASSWORD"),
                         .database = "orm_test",
                         .port = static_cast<unsigned>(std::stoul(test::env("ORM_TEST_MYSQL_PORT", "3306"))),
                         .unix_socket = test::env("ORM_TEST_MYSQL_SOCKET"),
                         .ssl_ca = {}});
#endif
  if(std::getenv("ORM_TEST_REQUIRE_ALL")) FAIL("ORM_TEST_PG_DML / ORM_TEST_MYSQL_DML_USER is not set");
  return nullptr;
}
} // namespace

TEST_CASE("T-22: DML だけの権限で CRUD でき、apply と rollback は失敗して何も残らない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db admin(backend.connect());
      if(admin.dialect() == orm::Dialect::sqlite) continue;
      auto driver = restricted(admin.dialect());
      if(!driver) continue;
      orm::Db app(std::move(driver));
      test::Migrations m(admin, "privilege", {"One", "Two"});
      REQUIRE(orm::migrate::generate(m.dir, "a", orm::schema_of<steps::One>(), admin.dialect()).has_value());

      // 履歴テーブルがない状態では、何も作らない。
      CHECK_THROWS_AS(orm::migrate::apply(app, m.dir), orm::Error);
      CHECK_THROWS_AS(admin.run("SELECT * FROM _orm_migrations"), orm::Error);
      CHECK(test::catalog(admin, {"One"}).empty());

      CHECK(orm::migrate::apply(admin, m.dir).size() == 1);
      if(admin.dialect() == orm::Dialect::postgres) {
        const auto user = test::text_of(app.run("SELECT current_user::text").rows.at(0).at(0));
        admin.run("GRANT SELECT, INSERT, UPDATE, DELETE ON " + orm::quote_ident(admin.dialect(), "One") + " TO " + orm::quote_ident(admin.dialect(), user));
      }
      app.insert(steps::One{1});
      CHECK(app.save(steps::One{1}) == 0); // 主キーだけなので更新する列がない
      CHECK(app.from<steps::One>().count() == 1);
      CHECK(app.from<steps::One>().where(col<^^steps::One::id> == 1).update(col<^^steps::One::id>.set(2)) == 1);

      REQUIRE(orm::migrate::generate(m.dir, "b", orm::schema_of<steps::OneWithNote, steps::Two>(), admin.dialect()).has_value());
      const auto state = test::catalog(admin, {"One", "Two"});
      CHECK_THROWS_AS(orm::migrate::apply(app, m.dir), orm::Error);
      CHECK_THROWS_AS(orm::migrate::rollback(app, m.dir, true), orm::Error);
      CHECK_THROWS_AS(app.run("DROP TABLE " + orm::quote_ident(app.dialect(), "One")), orm::Error);
      CHECK(test::catalog(admin, {"One", "Two"}) == state);
      CHECK(history(admin) == "0001_a=1 ");
      CHECK(app.from<steps::One>().count() == 1);
      // 失敗した後も、権限のあるユーザーはそのまま適用できる。
      CHECK(orm::migrate::apply(admin, m.dir).size() == 1);
    }
  }
}
