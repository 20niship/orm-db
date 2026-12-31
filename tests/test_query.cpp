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

TEST_CASE("insert_many は複数行 VALUES を bind 上限で分割し、1 transaction で入れる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto a = db.insert(Author{0, "a@example.com", "a", Role::member});
      // 1 行 3 個なので、この件数は 1 文の bind 上限を超える。
      const int n = static_cast<int>(db.driver().max_params() / 3) + 1000;
      std::vector<Article> rows;
      for(int i = 0; i < n; ++i) rows.push_back({0, a.id, "t", i});
      int inserts = 0, commits = 0;
      db.on_query = [&](const orm::QueryEvent& e) {
        inserts += e.sql.starts_with("INSERT");
        commits += e.sql == "COMMIT";
      };
      db.insert_many(rows);
      CHECK(inserts > 1);
      CHECK(inserts < 10);
      CHECK(commits == 1);
      CHECK(db.from<Article>().count() == n);

      // id を指定する行と省く行が混ざってもよい。
      db.insert_many(std::vector<Article>{{0, a.id, "auto", 0}, {10000000, a.id, "fixed", 0}});
      CHECK(db.from<Article>().where(col<^^Article::id> == 10000000).first()->title == "fixed");

      // 後ろの分割で失敗しても、前の行は残らない。
      rows.back().author_id = a.id + 100;
      CHECK_THROWS_AS(db.insert_many(rows), orm::ForeignKeyViolation);
      CHECK(db.from<Article>().count() == n + 2);
    }
  }
}

TEST_CASE("upsert は衝突した行を更新するか、何もしない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto by_email = orm::on_conflict<^^Author::email>();
      const auto one = [&] { return db.from<Author>().where(col<^^Author::email> == "a@example.com").first().value(); };

      db.upsert(Author{0, "a@example.com", "first", Role::member}, by_email.update<^^Author::name>());
      const auto id = one().id;
      db.upsert(Author{0, "a@example.com", "second", Role::admin}, by_email.update<^^Author::name>());
      CHECK(one().id == id);
      CHECK(one().name == "second");
      CHECK(one().role == Role::member); // 指定していない列は変えない
      db.upsert(Author{0, "a@example.com", "third", Role::admin}, by_email.update<^^Author::name, ^^Author::role>());
      CHECK(one().role == Role::admin);
      db.upsert(Author{0, "a@example.com", "ignored", Role::member}, by_email.do_nothing());
      CHECK(one().name == "third");
      CHECK(db.from<Author>().count() == 1);
      // 衝突以外のエラーは無視しない。
      CHECK_THROWS_AS(db.upsert(Article{0, id + 100, "x", 0}, orm::on_conflict<^^Article::id>().do_nothing()), orm::ForeignKeyViolation);
    }
  }
}
