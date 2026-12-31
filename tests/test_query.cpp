// エラー分類、ログ、insert_many、upsert、join と集計、transaction の設定。
#include "orm/migrate.hpp"
#include "test_util.hpp"

using orm::col;

namespace {

enum class Role { member, admin };

struct Author {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(64) ]] std::string email;
  std::string name;
  Role role;
};
struct Article {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::references(^^Author::id, orm::OnDelete::restrict_), = orm::index ]] std::int64_t author_id;
  std::string title;
  int likes;
};

void reset(orm::Db& db, const std::string& label) {
  test::drop_tables(db, {"Article", "Author", "_orm_migrations"});
  const auto dir = test::temp("query_" + label);
  orm::migrate::generate(dir, "init", orm::schema_of<Article, Author>(), db.dialect());
  orm::migrate::apply(db, dir);
  std::filesystem::remove_all(dir);
}

} // namespace

TEST_CASE("一意制約と FK 違反は専用の例外になる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto a = db.insert(Author{0, "a@example.com", "a", Role::member});
      CHECK_THROWS_AS(db.insert(Author{0, "a@example.com", "dup", Role::member}), orm::UniqueViolation);
      CHECK_THROWS_AS(db.insert(Author{a.id, "b@example.com", "dup", Role::member}), orm::UniqueViolation);
      CHECK_THROWS_AS(db.insert(Article{0, a.id + 100, "x", 0}), orm::ForeignKeyViolation);
      db.insert(Article{0, a.id, "x", 0});
      CHECK_THROWS_AS(db.from<Author>().where(col<^^Author::id> == a.id).remove(), orm::ForeignKeyViolation);
    }
  }
}

TEST_CASE("on_query は SQL・行数・失敗を通知し、bind 値を含まない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      std::vector<std::string> sql;
      std::vector<std::int64_t> rows;
      int failed = 0;
      db.on_query = [&](const orm::QueryEvent& e) {
        sql.emplace_back(e.sql);
        rows.push_back(e.rows);
        failed += e.failed;
        CHECK(e.elapsed.count() >= 0);
        throw orm::Error("hook の例外は無視される");
      };
      db.insert(Author{0, "secret@example.com", "s", Role::member});
      db.from<Author>().where(col<^^Author::email> == "secret@example.com").all();
      db.from<Author>().where(col<^^Author::email> == "secret@example.com").update(col<^^Author::name>.set("t"));
      CHECK_THROWS_AS(db.insert(Author{0, "secret@example.com", "s", Role::member}), orm::UniqueViolation);
      REQUIRE(sql.size() == 4);
      for(const auto& s : sql) CHECK(s.find("secret") == std::string::npos);
      CHECK(rows[1] == 1);
      CHECK(rows[2] == 1);
      CHECK(failed == 1);
    }
  }
}
