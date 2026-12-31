#include <thread>

#include "orm/migrate.hpp"
#include "test_models.hpp"
#include "test_util.hpp"

using orm::col;
using namespace v1;

namespace {

const orm::Blob bytes{std::byte{0}, std::byte{255}, std::byte{'\''}};
const std::string evil = "x'; DROP TABLE \"User\"; --";

struct Fixture {
  User a, b;
};

// テーブルを作り直して 2 ユーザー + 3 投稿を入れる。
Fixture seed(orm::Db& db, const std::string& label) {
  test::drop_tables(db, {"Post", "User", "_orm_migrations"});
  const auto dir = test::temp("crud_" + label);
  orm::migrate::generate(dir, "init", orm::schema_of<Post, User>(), db.dialect());
  orm::migrate::apply(db, dir);
  std::filesystem::remove_all(dir);

  Fixture f;
  f.a = db.insert(User{0, "a@example.com", evil, 30});
  f.b = db.insert(User{0, "b@example.com", "bob", 17});
  db.insert_many(std::vector<Post>{{0, f.a.id, "one", true, std::nullopt, 1.5, bytes}, {0, f.a.id, "two", false, "text", -2.25, {}}, {0, f.b.id, "three", true, "", 0, bytes}});
  return f;
}

} // namespace

TEST_CASE("insert と where / order_by / limit") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      const auto [a, b] = seed(db, backend.name);
      CHECK(a.id > 0);
      CHECK(b.id > a.id);
      const User dup{0, "a@example.com", "dup", 1};
      CHECK_THROWS_AS(db.insert(dup), orm::Error);
      CHECK(db.from<User>().count() == 2);
      CHECK(db.from<User>().where(col<^^User::name> == evil).first()->id == a.id);
      CHECK(db.from<User>().where(col<^^User::name>.contains("%")).count() == 0);
      CHECK(db.from<User>().where(col<^^User::age> >= 18 || col<^^User::email>.starts_with("b@")).count() == 2);
      CHECK(db.from<User>().where(!(col<^^User::id>.in({a.id}))).all().at(0).id == b.id);
      CHECK(db.from<User>().order_by(col<^^User::age>.asc()).offset(1).all().at(0).id == a.id);
      CHECK(db.from<User>().order_by(col<^^User::age>.asc()).limit(1).all().at(0).id == b.id);
    }
  }
}

TEST_CASE("型の往復と relation の読み込み") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      const auto [a, b] = seed(db, backend.name);
      const auto posts = db.from<Post>().order_by(col<^^Post::id>.asc()).all();
      REQUIRE(posts.size() == 3);
      CHECK(posts[0].published);
      CHECK_FALSE(posts[1].published);
      CHECK_FALSE(posts[0].body.has_value());
      CHECK(posts[1].body == "text");
      CHECK(posts[2].body == "");
      CHECK(posts[0].raw == bytes);
      CHECK(posts[1].raw.empty());
      CHECK(posts[1].score == -2.25);
      // bind 値のあるクエリ (MySQL では prepared statement) でも同じ値を読む。
      CHECK(db.from<Post>().where(col<^^Post::id> == posts[1].id).first()->score == -2.25);
      CHECK(db.from<Post>().where(col<^^Post::body>.is_null()).count() == 1);
      CHECK(db.parents<^^Post::author_id>(posts).at(b.id).name == "bob");
      CHECK(db.children<^^Post::author_id>(std::vector{a, b}).at(a.id).size() == 2);
    }
  }
}

TEST_CASE("update / remove は where を必須にする") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      auto [a, b] = seed(db, backend.name);
      CHECK_THROWS_AS(db.from<User>().update(col<^^User::age>.set(1)), orm::Error);
      CHECK_THROWS_AS(db.from<User>().remove(), orm::Error);
      CHECK_THROWS_AS(db.from<User>().all_rows().limit(1).remove(), orm::Error);
      CHECK(db.from<User>().where(col<^^User::id> == b.id).update(col<^^User::age>.set(18)) == 1);
      a.age = 31;
      CHECK(db.save(a) == 1);
    }
  }
}

TEST_CASE("入れ子 transaction は内側だけ rollback する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      seed(db, backend.name);
      db.transaction([&] {
        db.insert(User{0, "c@example.com", "c", 1});
        const auto failing = [&] {
          db.transaction([&] {
            db.insert(User{0, "d@example.com", "d", 1});
            throw orm::Error("boom");
          });
        };
        CHECK_THROWS_AS(failing(), orm::Error);
      });
      CHECK(db.from<User>().count() == 3);
    }
  }
}

TEST_CASE("生SQL") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      seed(db, backend.name);
      struct Stat {
        std::int64_t n;
      };
      const auto sql = "SELECT COUNT(*) AS n FROM " + orm::quote_ident(db.dialect(), "Post") + " WHERE published = ?";
      CHECK(db.query(orm::unsafe_sql(sql), true).rows.at(0).at(0) == orm::Value(std::int64_t{2}));
      CHECK(db.query_as<Stat>("SELECT 2 AS n").at(0).n == 2);
      CHECK(db.query(orm::unsafe_sql("SELECT ?"), "a?b").rows.at(0).at(0) == orm::Value(std::string("a?b")));
      CHECK_THROWS_AS(db.query("SELECT 1; SELECT 2"), orm::Error);
    }
  }
}

TEST_CASE("Pool は接続を再利用し、上限で待つ") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      seed(db, backend.name);
      orm::Pool pool(backend.connect, 1);
      orm::Db* first = nullptr;
      {
        auto h = pool.acquire();
        first = h.get();
      }
      auto h = pool.acquire();
      CHECK(h.get() == first);
      std::thread t([&] {
        auto h2 = pool.acquire();
        CHECK(h2->from<User>().count() == 2);
      });
      h.reset();
      t.join();
    }
  }
}
