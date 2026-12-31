#include <chrono>

#include "orm/migrate.hpp"
#include "test_util.hpp"

using orm::col;
using namespace std::chrono;

namespace {

// モデルのテーブルを作り直す。
template <class... Models> void create(orm::Db& db, const std::string& label) {
  test::drop_tables(db, {orm::table_name<Models>..., "_orm_migrations"});
  const auto dir = test::temp("types_" + label);
  orm::migrate::generate(dir, "init", orm::schema_of<Models...>(), db.dialect());
  orm::migrate::apply(db, dir);
  std::filesystem::remove_all(dir);
}

struct Times {
  [[= orm::primary_key]] std::int64_t id;
  sys_time<microseconds> at;
  local_time<microseconds> local;
  year_month_day day;
  microseconds time;
  std::optional<sys_time<microseconds>> maybe_at;
  std::optional<year_month_day> maybe_day;
};

enum class Role { member, admin };
struct Account {
  [[= orm::primary_key]] std::int64_t id;
  Role role;
  std::optional<Role> sub;
};

// 列挙子の追加 (e2) と、列の追加、列の rename (e3)
namespace e1 {
enum class Kind { a, b };
struct Item {
  [[= orm::primary_key]] std::int64_t id;
  Kind kind;
};
} // namespace e1
namespace e2 {
enum class Kind { a, b, c };
struct Item {
  [[= orm::primary_key]] std::int64_t id;
  Kind kind;
  std::optional<Kind> other;
};
} // namespace e2
namespace e3 {
struct Item {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::renamed_from("kind")]] e2::Kind type;
};
} // namespace e3
namespace e4 {
struct Item {
  [[= orm::primary_key]] std::int64_t id;
  e1::Kind type;
};
} // namespace e4

} // namespace

TEST_CASE("enum class は名前で保存し、未知の値は例外") {
  CHECK_THROWS_AS(orm::to_value(static_cast<Role>(99)), orm::Error);
  CHECK_THROWS_AS(orm::from_value<Role>(orm::Value(std::string("root"))), orm::Error);
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      create<Account>(db, backend.name);
      db.insert(Account{1, Role::admin, {}});
      db.insert(Account{2, Role::member, Role::admin});
      CHECK(db.from<Account>().where(col<^^Account::role> == Role::admin).all().at(0).id == 1);
      CHECK(db.from<Account>().where(col<^^Account::sub>.in({Role::admin})).all().at(0).sub == Role::admin);
      const auto table = orm::quote_ident(db.dialect(), "Account");
      // CHECK が効くので、生SQL でも未知の値は入らない。大文字小文字も区別する。
      for(const char* bad : {"root", "Admin"}) CHECK_THROWS_AS(db.query(orm::unsafe_sql("INSERT INTO " + table + " VALUES (3, ?, NULL)"), bad), orm::Error);
      test::drop_tables(db, {"Account", "_orm_migrations"});
    }
  }
}

TEST_CASE("enum の列挙子の追加、削除、列の rename が migration できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::drop_tables(db, {"Item", "_orm_migrations"});
      const auto dir = test::temp(std::string("enum_") + backend.name);
      const auto step = [&](const char* name, const orm::Schema& s, bool force = false) {
        CHECK(orm::migrate::generate(dir, name, s, db.dialect(), force).has_value());
        CHECK(orm::migrate::apply(db, dir).size() == 1);
        CHECK_FALSE(orm::migrate::generate(dir, "again", s, db.dialect()).has_value());
      };
      step("a", orm::schema_of<e1::Item>());
      db.insert(e1::Item{1, e1::Kind::b});
      step("b", orm::schema_of<e2::Item>()); // 追加は destructive ではない
      db.insert(e2::Item{2, e2::Kind::c, e2::Kind::a});
      step("c", orm::schema_of<e3::Item>(), true); // other を削除
      CHECK(db.from<e3::Item>().where(col<^^e3::Item::type> == e2::Kind::c).count() == 1);
      const auto insert = "INSERT INTO " + orm::quote_ident(db.dialect(), "Item") + " VALUES (3, 'z')";
      CHECK_THROWS_AS(db.query(orm::unsafe_sql(insert)), orm::Error);
      // 列挙子の削除は destructive。使っている行があれば適用に失敗する。
      const auto narrow = orm::schema_of<e4::Item>();
      CHECK_THROWS_AS(orm::migrate::generate(dir, "d", narrow, db.dialect()), orm::Error);
      CHECK(orm::migrate::generate(dir, "d", narrow, db.dialect(), true).has_value());
      CHECK_THROWS_AS(orm::migrate::apply(db, dir), orm::Error);
      CHECK(db.from<e3::Item>().count() == 2);
      std::filesystem::remove_all(dir);
      test::drop_tables(db, {"Item", "_orm_migrations"});
    }
  }
}

TEST_CASE("chrono の 4 型: うるう日、マイクロ秒、1970 年以前が往復する") {
  const Times leap{1, sys_days{2024y / February / 29} + 23h + 59min + 59s + 999999us, local_days{2024y / February / 29} + 12h + 1us, 2024y / February / 29, 23h + 59min + 59s + 999999us, {}, {}};
  const Times old{2, sys_days{1901y / January / 2} + 3h + 100ms, local_days{1969y / December / 31} + 23h, 1000y / January / 1, 0us, sys_days{1969y / July / 20} + 20h, 1969y / July / 20};
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      create<Times>(db, backend.name);
      for(const auto& t : {leap, old}) {
        const auto r = db.insert(t);
        CHECK(r.at == t.at);
        const auto read = db.from<Times>().where(col<^^Times::id> == t.id).first();
        REQUIRE(read.has_value());
        CHECK(read->at == t.at);
        CHECK(read->local == t.local);
        CHECK(read->day == t.day);
        CHECK(read->time == t.time);
        CHECK(read->maybe_at == t.maybe_at);
        CHECK(read->maybe_day == t.maybe_day);
      }
      CHECK(db.from<Times>().where(col<^^Times::at> == leap.at && col<^^Times::local> == leap.local && col<^^Times::day> == leap.day && col<^^Times::time> == leap.time).count() == 1);
      CHECK(db.from<Times>().where(col<^^Times::at> < sys_days{1970y / January / 1}).all().at(0).id == 2);
      CHECK(db.from<Times>().order_by(col<^^Times::at>.asc()).all().at(0).id == 2);

      // session は UTC。サーバーや OS のタイムゾーンに依存しない。
      struct Now {
        sys_time<microseconds> t;
      };
      const auto now = db.query_as<Now>("SELECT CURRENT_TIMESTAMP AS t").at(0).t;
      CHECK(abs(now - floor<microseconds>(system_clock::now())) < 1min);
      test::drop_tables(db, {"Times", "_orm_migrations"});
    }
  }
}

TEST_CASE("chrono の不正な値は例外") {
  CHECK_THROWS_AS(orm::to_value(year_month_day{2023y / February / 29}), orm::Error);
  CHECK_THROWS_AS(orm::to_value(year_month_day{}), orm::Error);
  CHECK_THROWS_AS(orm::to_value(microseconds(24h)), orm::Error);
  CHECK_THROWS_AS(orm::to_value(microseconds(-1)), orm::Error);
  CHECK_THROWS_AS(orm::from_value<year_month_day>(orm::Value(std::string("2023-02-29"))), orm::Error);
  CHECK_THROWS_AS(orm::from_value<microseconds>(orm::Value(std::string("12:00:00.1234567"))), orm::Error);
  CHECK_THROWS_AS((orm::from_value<sys_time<microseconds>>(orm::Value(std::string("2024-01-01 00:00:00+09")))), orm::Error);
  CHECK(orm::from_value<sys_time<microseconds>>(orm::Value(std::string("2024-01-01 00:00:00.5+00"))) == sys_days{2024y / January / 1} + 500ms);
}
