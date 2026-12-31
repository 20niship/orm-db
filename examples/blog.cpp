// 使い方: blog_example generate init && blog_example apply && blog_example
#include <iostream>

#include "drv/sqlite/driver.hpp"
#include "orm/db.hpp"
#include "orm/migrate.hpp"

struct User {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(255) ]] std::string email;
  std::string name;
  [[= orm::default_sql("CURRENT_TIMESTAMP")]] std::optional<std::string> created_at;
};
struct Post {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::references(^^User::id, orm::OnDelete::cascade), = orm::index ]] std::int64_t author_id;
  std::string title;
};

int main(int argc, char** argv) {
  const auto connect = [] { return orm::sqlite("blog.db"); };
  if(argc > 1) return orm::migrate::cli<User, Post>(argc, argv, orm::Dialect::sqlite, connect);

  using orm::col;
  orm::Db db(connect());
  db.transaction([&] {
    const auto u = db.insert(User{0, "alice@example.com", "alice", std::nullopt});
    db.insert(Post{0, u.id, "hello"});
  });
  const auto users = db.from<User>().where(col<^^User::email>.contains("@example.com")).limit(10).all();
  const auto posts = db.children<^^Post::author_id>(users);
  for(const auto& u : users) std::cout << u.name << ": " << (posts.contains(u.id) ? posts.at(u.id).size() : 0) << " posts\n";
}
