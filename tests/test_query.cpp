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
