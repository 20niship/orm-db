// 循環 FK (4-4)。
#include "test_catalog.hpp"

using orm::col;

namespace {

namespace cyc {
struct Team;
struct Player {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::references(^^Team, "id", orm::OnDelete::set_null), = orm::index ]] std::optional<std::int64_t> team_id;
};
struct Team {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[= orm::references(^^Player::id, orm::OnDelete::set_null)]] std::optional<std::int64_t> captain_id;
};
} // namespace cyc

// 3 つのテーブルの循環。片方は unique 列を参照する。
namespace ring {
struct B;
struct C;
struct A {
  [[= orm::primary_key]] std::int64_t id;
  [[ = orm::references(^^B, "code"), = orm::max_length(32) ]] std::optional<std::string> b;
};
struct B {
  [[= orm::primary_key]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(32) ]] std::string code;
  [[= orm::references(^^C, "id")]] std::optional<std::int64_t> c;
};
struct C {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^A::id)]] std::optional<std::int64_t> a;
};
} // namespace ring

namespace flat {
struct Player {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[= orm::index]] std::optional<std::int64_t> team_id;
};
struct Team {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  std::optional<std::int64_t> captain_id;
};
} // namespace flat

} // namespace

TEST_CASE("相互参照する 2 テーブルを作り、戻して、もう一度作れる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "cycle", {"Player", "Team"});
      const auto state = [&] { return test::catalog(db, {"Player", "Team"}); };
      const auto schema = orm::schema_of<cyc::Player, cyc::Team>();
      m.step("a", schema);
      const auto created = state();

      auto player = db.insert(cyc::Player{0, std::nullopt});
      const auto team = db.insert(cyc::Team{0, player.id});
      player.team_id = team.id;
      CHECK(db.save(player) == 1);
      CHECK_THROWS_AS(db.insert(cyc::Player{0, 999}), orm::ForeignKeyViolation);
      CHECK_THROWS_AS(db.insert(cyc::Team{0, 999}), orm::ForeignKeyViolation);

      CHECK(db.children<^^cyc::Player::team_id>(std::vector<cyc::Team>{team}).at(team.id).size() == 1);
      CHECK(db.parents<^^cyc::Player::team_id>(std::vector<cyc::Player>{player}).count(team.id) == 1);
      CHECK(db.from<cyc::Player>().inner_join<^^cyc::Player::team_id>().all().size() == 1);
      db.from<cyc::Team>().where(col<^^cyc::Team::id> == team.id).remove();
      CHECK_FALSE(db.from<cyc::Player>().first()->team_id.has_value());

      // 両方のテーブルを削除する down.sql は、先に FK を外す。
      CHECK(orm::migrate::rollback(db, m.dir, true) == "0001_a");
      CHECK(state().empty());
      CHECK(orm::migrate::apply(db, m.dir).size() == 1);
      CHECK(state() == created);
    }
  }
}

TEST_CASE("3 テーブルの循環を作成、削除できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "ring", {"A", "B", "C"});
      m.step("a", orm::schema_of<ring::A, ring::B, ring::C>());
      CHECK_THROWS_AS(db.insert(ring::A{1, "none"}), orm::ForeignKeyViolation);
      CHECK_THROWS_AS(db.insert(ring::B{1, "b", 9}), orm::ForeignKeyViolation);
      CHECK_THROWS_AS(db.insert(ring::C{1, 9}), orm::ForeignKeyViolation);
      m.step("drop", {});
      CHECK(test::catalog(db, {"A", "B", "C"}).empty());
      CHECK(orm::migrate::rollback(db, m.dir, true) == "0002_drop");
      CHECK_THROWS_AS(db.insert(ring::C{1, 9}), orm::ForeignKeyViolation);
    }
  }
}

TEST_CASE("既存のテーブルに循環 FK を付けると、行を保ったまま付く。孤立した行があれば失敗する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      for(const bool orphan : {false, true}) {
        CAPTURE(orphan);
        orm::Db db(backend.connect());
        test::Migrations m(db, "add_cycle", {"Player", "Team"});
        m.step("a", orm::schema_of<flat::Player, flat::Team>());
        db.insert(flat::Team{0, std::nullopt});
        db.insert(flat::Player{0, orphan ? 999 : 1});
        REQUIRE(orm::migrate::generate(m.dir, "b", orm::schema_of<cyc::Player, cyc::Team>(), db.dialect(), true).has_value());
        if(orphan)
          CHECK_THROWS_AS(orm::migrate::apply(db, m.dir), orm::Error);
        else
          CHECK(orm::migrate::apply(db, m.dir).size() == 1);
        CHECK(db.from<flat::Player>().count() == 1);
        CHECK(db.from<flat::Team>().count() == 1);
      }
    }
  }
}
