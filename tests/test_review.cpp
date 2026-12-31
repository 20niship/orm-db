// review で見つけた不具合の回帰テスト。
#include <cmath>
#include <fstream>
#include <limits>

#include "orm/migrate.hpp"
#include "test_util.hpp"

using orm::col;
using namespace std::chrono;

namespace {
struct Real {
  [[= orm::primary_key]] std::int64_t id;
  double d;
};
namespace s1 {
struct Seq {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  std::string name;
};
} // namespace s1
namespace s2 {
struct Seq {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  std::optional<std::string> name;
  [[= orm::default_sql("CURRENT_TIMESTAMP")]] std::optional<sys_time<microseconds>> at;
};
} // namespace s2
namespace k1 {
struct Parent {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::unique]] std::int64_t code;
};
struct Child {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^Parent::code)]] std::int64_t parent_code;
};
} // namespace k1
namespace k2 {
struct Parent {
  [[= orm::primary_key]] std::int64_t id;
  [[ = orm::unique, = orm::renamed_from("code") ]] std::int64_t number;
};
struct Child {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^Parent::number)]] std::int64_t parent_code;
};
} // namespace k2
struct Node {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::unique]] std::string code;
  [[= orm::references(^^Node::code)]] std::optional<std::string> parent;
};
struct LongTableNameForTheIdentifierLimit {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::index]] std::int64_t a_rather_long_column_name_here;
};

void migrate(orm::Db& db, const std::filesystem::path& dir, const orm::Schema& s) {
  CHECK(orm::migrate::generate(dir, "step", s, db.dialect(), true).has_value());
  CHECK(orm::migrate::apply(db, dir).size() == 1);
}
} // namespace

TEST_CASE("bind 値のある SELECT でも浮動小数が往復する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::drop_tables(db, {"Real", "_orm_migrations"});
      const auto dir = test::temp(std::string("real_") + backend.name);
      migrate(db, dir, orm::schema_of<Real>());
      std::int64_t id = 0;
      for(const double d : {1.0 / 3, -2.25, std::numeric_limits<double>::max(), -std::numeric_limits<double>::denorm_min()}) {
        db.insert(Real{++id, d});
        CHECK(db.from<Real>().where(col<^^Real::id> == id).first()->d == d);
      }
      std::filesystem::remove_all(dir);
      test::drop_tables(db, {"Real", "_orm_migrations"});
    }
  }
}

TEST_CASE("失敗した文を握りつぶした transaction は、黙って rollback しない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::drop_tables(db, {"Real", "_orm_migrations"});
      const auto dir = test::temp(std::string("abort_") + backend.name);
      migrate(db, dir, orm::schema_of<Real>());
      bool committed = true;
      try {
        db.transaction([&] {
          db.insert(Real{1, 0});
          CHECK_THROWS_AS(db.insert(Real{1, 0}), orm::Error);
        });
      } catch(const orm::Error&) { // PostgreSQL は全体が rollback になる
        committed = false;
      }
      CHECK(committed == (db.dialect() != orm::Dialect::postgres));
      CHECK(db.from<Real>().count() == (committed ? 1 : 0));
      CHECK_FALSE(db.in_transaction());
      std::filesystem::remove_all(dir);
      test::drop_tables(db, {"Real", "_orm_migrations"});
    }
  }
}

TEST_CASE("unique 列を参照する FK を作成し、参照先の列を rename できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::drop_tables(db, {"Child", "Parent", "_orm_migrations"});
      const auto dir = test::temp(std::string("fk_unique_") + backend.name);
      migrate(db, dir, orm::schema_of<k1::Child, k1::Parent>());
      db.insert(k1::Parent{1, 10});
      db.insert(k1::Child{1, 10});
      migrate(db, dir, orm::schema_of<k2::Child, k2::Parent>());
      CHECK(db.from<k2::Child>().count() == 1);
      const k2::Child orphan{2, 99};
      CHECK_THROWS_AS(db.insert(orphan), orm::Error);
      std::filesystem::remove_all(dir);
      test::drop_tables(db, {"Child", "Parent", "_orm_migrations"});
    }
  }
}

TEST_CASE("自テーブルの unique 列を参照する FK を作成できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::drop_tables(db, {"Node", "_orm_migrations"});
      const auto dir = test::temp(std::string("self_fk_") + backend.name);
      migrate(db, dir, orm::schema_of<Node>());
      db.insert(Node{1, "root", {}});
      db.insert(Node{2, "leaf", "root"});
      const Node orphan{3, "x", "missing"};
      CHECK_THROWS_AS(db.insert(orphan), orm::Error);
      std::filesystem::remove_all(dir);
      test::drop_tables(db, {"Node", "_orm_migrations"});
    }
  }
}

TEST_CASE("MySQL の上限を超える名前は generate で止める") {
  const auto dir = test::temp("long_name");
  const auto schema = orm::schema_of<LongTableNameForTheIdentifierLimit>();
  CHECK_THROWS_AS(orm::migrate::generate(dir, "a", schema, orm::Dialect::mysql), orm::Error);
  CHECK_FALSE(std::filesystem::exists(dir));
}

#ifdef ORM_WITH_SQLITE
TEST_CASE("SQLite の作り直しは AUTOINCREMENT の採番位置を保ち、計算する DEFAULT の列を追加できる") {
  orm::Db db(orm::sqlite(":memory:"));
  const auto dir = test::temp("sequence");
  migrate(db, dir, orm::schema_of<s1::Seq>());
  db.insert(s1::Seq{0, "a"});
  db.insert(s1::Seq{0, "b"});
  db.from<s1::Seq>().where(col<^^s1::Seq::id> == 2).remove();
  migrate(db, dir, orm::schema_of<s2::Seq>());
  const auto next = db.insert(s2::Seq{0, "c", {}});
  CHECK(next.id == 3);
  CHECK(next.at.has_value());
  CHECK(db.from<s2::Seq>().where(col<^^s2::Seq::id> == 1).first()->at.has_value());
  std::filesystem::remove_all(dir);
}

TEST_CASE("CRLF に変換された up.sql も適用でき、適用済みの扱いは変わらない") {
  orm::Db db(orm::sqlite(":memory:"));
  const auto dir = test::temp("crlf");
  const auto out = orm::migrate::generate(dir, "a", orm::schema_of<Real>(), db.dialect());
  REQUIRE(out.has_value());
  std::string text;
  {
    std::ifstream in(*out / "up.sql", std::ios::binary);
    for(char c; in.get(c);) text += c == '\n' ? std::string("\r\n") : std::string(1, c);
  }
  std::ofstream(*out / "up.sql", std::ios::binary) << text;
  CHECK(orm::migrate::apply(db, dir).size() == 1);
  CHECK(orm::migrate::apply(db, dir).empty());
  CHECK(db.from<Real>().count() == 0);
  std::filesystem::remove_all(dir);
}
#endif
