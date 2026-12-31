#include <fstream>

#include "orm/migrate.hpp"
#include "test_models.hpp"
#include "test_util.hpp"

using orm::col;

// v2: name -> display_name (rename)、age を bigint に (型変更)、bio 追加
namespace v2 {
struct User {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[= orm::unique]] std::string email;
  [[= orm::renamed_from("name")]] std::string display_name;
  std::int64_t age;
  [[= orm::default_sql("'none'")]] std::optional<std::string> bio;
};
struct Post {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::references(^^User::id, orm::OnDelete::cascade), = orm::index ]] std::int64_t author_id;
  std::string title;
  bool published;
  std::optional<std::string> body;
  double score;
  orm::Blob raw;
};
} // namespace v2

// table rename、FK の付け外し、列の追加削除、index の変更
namespace r1 {
struct[[= orm::table("team")]] Team {
  [[= orm::primary_key]] std::int64_t id;
};
struct[[= orm::table("member")]] Member {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::index]] std::int64_t team_id;
  std::string old_note;
};
} // namespace r1
namespace r2 {
struct[[ = orm::table("squad"), = orm::renamed_from("team") ]] Team {
  [[= orm::primary_key]] std::int64_t id;
};
struct[[= orm::table("member")]] Member {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^Team::id, orm::OnDelete::cascade)]] std::int64_t team_id;
  std::optional<std::int64_t> score;
};
} // namespace r2
namespace r3 {
struct[[= orm::table("member")]] Member {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::unique]] std::int64_t team_id;
  std::optional<std::int64_t> score;
};
} // namespace r3

TEST_CASE("generate / apply: 差分なし、不正な名前、適用済みの書き換え検知") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::drop_tables(db, {"Post", "User", "_orm_migrations"});
      const auto dir = test::temp(std::string("basic_") + backend.name);
      const auto schema = orm::schema_of<v1::Post, v1::User>();
      CHECK(orm::migrate::generate(dir, "init", schema, db.dialect()).has_value());
      CHECK_FALSE(orm::migrate::generate(dir, "again", schema, db.dialect()).has_value());
      CHECK_THROWS_AS(orm::migrate::generate(dir, "../x", schema, db.dialect()), orm::Error);
      CHECK(orm::migrate::apply(db, dir).size() == 1);
      CHECK(orm::migrate::apply(db, dir).empty());
      std::ofstream(dir / "0001_init" / "up.sql", std::ios::app) << "-- edited\n";
      CHECK_THROWS_AS(orm::migrate::apply(db, dir), orm::Error);
      std::filesystem::remove_all(dir);
    }
  }
}

TEST_CASE("列の rename と型変更でデータと子行が残る") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::drop_tables(db, {"Post", "User", "_orm_migrations"});
      const auto dir = test::temp(std::string("upgrade_") + backend.name);
      orm::migrate::generate(dir, "init", orm::schema_of<v1::Post, v1::User>(), db.dialect());
      orm::migrate::apply(db, dir);
      const auto a = db.insert(v1::User{0, "a@example.com", "alice", 30});
      db.insert(v1::Post{0, a.id, "one", true, std::nullopt, 0, {}});

      const auto next = orm::schema_of<v2::Post, v2::User>();
      // age の型変更は destructive (SQLite は int32/64 とも INTEGER なので変更なし)
      const bool type_changes = db.dialect() != orm::Dialect::sqlite;
      if(type_changes) CHECK_THROWS_AS(orm::migrate::generate(dir, "v2", next, db.dialect()), orm::Error);
      CHECK(orm::migrate::generate(dir, "v2", next, db.dialect(), type_changes).has_value());
      CHECK(orm::migrate::apply(db, dir).size() == 1);

      CHECK(db.from<v2::Post>().count() == 1);
      const auto user = db.from<v2::User>().where(col<^^v2::User::id> == a.id).first();
      REQUIRE(user.has_value());
      CHECK(user->display_name == "alice");
      CHECK(user->bio == "none");
      CHECK(db.insert(v2::User{0, "e@example.com", "e", 5, std::nullopt}).id > 0);
      db.from<v2::User>().where(col<^^v2::User::id> == a.id).remove();
      CHECK(db.from<v2::Post>().count() == 0); // cascade
      std::filesystem::remove_all(dir);
    }
  }
}

TEST_CASE("table rename、FK の付け外し、index の変更") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::drop_tables(db, {"member", "squad", "team", "_orm_migrations"});
      const auto dir = test::temp(std::string("alter_") + backend.name);
      const auto step = [&](const char* name, const orm::Schema& s) {
        CHECK(orm::migrate::generate(dir, name, s, db.dialect(), true).has_value());
        CHECK(orm::migrate::apply(db, dir).size() == 1);
      };
      step("a", orm::schema_of<r1::Member, r1::Team>());
      db.insert(r1::Team{1});
      db.insert(r1::Member{10, 1, "x"});
      step("b", orm::schema_of<r2::Member, r2::Team>());
      CHECK(db.from<r2::Member>().count() == 1);
      const r2::Member orphan{11, 99, std::nullopt};
      CHECK_THROWS_AS(db.insert(orphan), orm::Error); // FK が効いている
      step("c", orm::schema_of<r3::Member>());        // FK と参照先テーブルを削除
      CHECK(db.from<r3::Member>().count() == 1);
      const r3::Member same_team{12, 1, std::nullopt};
      CHECK_THROWS_AS(db.insert(same_team), orm::Error); // unique
      test::drop_tables(db, {"member", "_orm_migrations"});
      std::filesystem::remove_all(dir);
    }
  }
}

#ifdef ORM_WITH_SQLITE
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
TEST_CASE("SQLite のテーブル作り直しで子行が消えない") {
  const auto dir = test::temp("rebuild");
  orm::Db db(orm::sqlite(":memory:"));
  const orm::Schema s1{{"p", {{.name = "id", .type = orm::Type::int64, .pk = true}, {.name = "v", .type = orm::Type::text}}, ""},
                       {"c", {{.name = "pid", .type = orm::Type::int64, .ref_table = "p", .ref_column = "id", .on_delete = orm::OnDelete::cascade}}, ""}};
  auto s2 = s1;
  s2[0].columns[1].nullable = true;
  orm::migrate::generate(dir, "a", s1, db.dialect());
  orm::migrate::apply(db, dir);
  db.run("INSERT INTO p VALUES (1, 'x')");
  db.run("INSERT INTO c VALUES (1)");
  orm::migrate::generate(dir, "b", s2, db.dialect());
  orm::migrate::apply(db, dir);
  CHECK(db.run("SELECT * FROM c").rows.size() == 1);
  db.run("DELETE FROM p");
  CHECK(db.run("SELECT * FROM c").rows.empty());
  std::filesystem::remove_all(dir);
}
#endif

#ifdef ORM_WITH_SQLITE
// transaction 内では PRAGMA foreign_keys = OFF が無視され、作り直しの DROP TABLE で子行が消える。
TEST_CASE("transaction 内の apply() は例外になり子行が残る") {
  const auto dir = test::temp("apply_in_tx");
  orm::Db db(orm::sqlite(":memory:"));
  const orm::Schema s1{{"p", {{.name = "id", .type = orm::Type::int64, .pk = true}, {.name = "v", .type = orm::Type::text}}, ""},
                       {"c", {{.name = "pid", .type = orm::Type::int64, .ref_table = "p", .ref_column = "id", .on_delete = orm::OnDelete::cascade}}, ""}};
  auto s2 = s1;
  s2[0].columns[1].nullable = true;
  orm::migrate::generate(dir, "a", s1, db.dialect());
  orm::migrate::apply(db, dir);
  db.run("INSERT INTO p VALUES (1, 'x')");
  db.run("INSERT INTO c VALUES (1)");
  orm::migrate::generate(dir, "b", s2, db.dialect());
  db.transaction([&] { CHECK_THROWS_AS(orm::migrate::apply(db, dir), orm::Error); });
  CHECK(db.run("SELECT * FROM c").rows.size() == 1);
  std::filesystem::remove_all(dir);
}
#endif

TEST_CASE("snapshot は版番号を持ち、版番号のない旧形式も読める") {
  const std::string legacy = "T \"p\"\nC \"id\" 2 0 1 0 0 0 0 \"\" \"\" \"\" 0\n";
  const auto schema = orm::migrate::parse(legacy);
  REQUIRE(schema.size() == 1);
  CHECK(schema[0].name == "p");
  CHECK(schema[0].columns.at(0).pk);
  const auto current = orm::migrate::serialize(schema);
  CHECK(current == "V 2\nT \"p\"\nC \"id\" 2 0 1 0 0 0 0 \"\" \"\" \"\" 0 0 0 0\n");
  CHECK(orm::migrate::serialize(orm::migrate::parse(current)) == current);
  CHECK_THROWS_AS(orm::migrate::parse("V 3\n" + legacy), orm::Error);
  CHECK_THROWS_AS(orm::migrate::parse("V x\n" + legacy), orm::Error);
  CHECK_THROWS_AS(orm::migrate::parse(legacy + "V 1\n"), orm::Error);
}
