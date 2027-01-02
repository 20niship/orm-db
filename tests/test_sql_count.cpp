// T-28: まとめて読み書きする処理の SQL の数を固定する (性能の回帰)。実行時間は比べない。
// related の SQL の数は test_relation.cpp で固定している。
#include "orm/migrate.hpp"
#include "test_util.hpp"

#ifdef ORM_WITH_SQLITE
using orm::col;

namespace {

struct[[= orm::table("cnt_User")]] User {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  int age;
};
struct[[= orm::table("cnt_Post")]] Post {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::references(^^User::id), = orm::index ]] std::int64_t author_id;
};

} // namespace

TEST_CASE("insert_many と relation の SQL の数") {
  orm::Db db(orm::sqlite(":memory:"));
  const auto dir = test::temp("sql_count");
  orm::migrate::generate(dir, "init", orm::schema_of<User, Post>(), db.dialect());
  orm::migrate::apply(db, dir);
  std::filesystem::remove_all(dir);

  std::size_t queries = 0;
  db.on_query = [&](const orm::QueryEvent&) { ++queries; };
  const auto count = [&](const auto& f) {
    queries = 0;
    f();
    return queries;
  };

  // SQLite は 1 行ずつ、他は 1000 行ずつ INSERT する。他は BEGIN と COMMIT だけ。
  const bool sqlite = db.dialect() == orm::Dialect::sqlite;
  const auto statements = [&](std::size_t rows) { return (sqlite ? rows : (rows + 999) / 1000) + 2; };
  CHECK(count([&] { db.insert_many(std::vector<User>{}); }) == 0);
  CHECK(count([&] { db.insert_many(std::vector<User>(1000, User{0, 1})); }) == statements(1000));
  CHECK(count([&] { db.insert_many(std::vector<User>(1001, User{0, 2})); }) == statements(1001));

  const auto users = db.from<User>().where(col<^^User::age> == 1).all();
  REQUIRE(users.size() == 1000);
  std::vector<Post> posts;
  for(const auto& u : users) posts.push_back({0, u.id});
  CHECK(count([&] { db.insert_many(posts); }) == statements(posts.size()));

  // 500 件のキーごとに SELECT が 1 つ。
  CHECK(count([&] { db.children<^^Post::author_id>(users); }) == 2);
  CHECK(count([&] { db.parents<^^Post::author_id>(posts); }) == 2);
  CHECK(count([&] { db.children<^^Post::author_id>(std::vector<User>{}); }) == 0);
  // 親 1 行、子は 1 行ずつ (採番 id を返すため)。BEGIN と COMMIT を足して 子 + 3。
  CHECK(count([&] { db.create_with<^^Post::author_id>(User{0, 3}, std::vector<Post>(5)); }) == 8);
}
#endif
