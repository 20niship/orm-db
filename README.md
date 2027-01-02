# orm-db: C++26 reflection を使う ORM

struct をそのままスキーマにする、C++26 の Prisma 風 ORM。SQLite、PostgreSQL、MySQL / MariaDB に対して、型付きのクエリと migration が使える。

- GCC 16.2 以降と CMake 3.30 以降が必要。対応するコンパイラは GCC だけで、Windows は未検証・対象外。
- 版は 0.1.0。

## 導入

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-16 -DCMAKE_C_COMPILER=gcc-16 -DORM_WITH_POSTGRES=ON
cmake --build build && ctest --test-dir build
```

利用側の CMake では、`add_subdirectory` か FetchContent で取り込み (または install して `find_package(orm)`)、`orm::orm` を link する。DB は `ORM_WITH_SQLITE` (既定 ON)、`ORM_WITH_POSTGRES`、`ORM_WITH_MYSQL` で選ぶ。

## 使用例

struct がそのままテーブルになる。

```cpp
#include <print>
#include "orm/db.hpp"
#include "orm/migrate.hpp"
#include "drv/sqlite/driver.hpp"

using orm::col;

struct User {
  [[=orm::primary_key, =orm::auto_increment]] std::int64_t id;
  [[=orm::unique, =orm::max_length(255)]] std::string email;
  std::string name;
  std::optional<int> age;  // optional は NULL 可
};

struct Post {
  [[=orm::primary_key, =orm::auto_increment]] std::int64_t id;
  [[=orm::references(^^User::id, orm::OnDelete::cascade), =orm::index]] std::int64_t author_id;
  std::string title;
};

void demo(orm::Db& db) {
  // 登録: 戻り値には採番された id が入る
  User alice = db.insert(User{.email = "alice@example.com", .name = "alice", .age = 30});
  db.insert_many(std::vector<User>{{.email = "bob@example.com", .name = "bob"},
                                   {.email = "carol@example.com", .name = "carol", .age = 41}});
  db.insert(Post{.author_id = alice.id, .title = "hello"});

  // 親と子をまとめて登録する。子の author_id は自動で入る
  db.create_with<^^Post::author_id>(User{.email = "dave@example.com", .name = "dave"},
                                    std::vector{Post{.title = "first"}, Post{.title = "second"}});

  // 一覧取得: 条件、並び替え、件数の指定
  const auto users = db.from<User>()
                         .where(col<^^User::age> >= 20 || col<^^User::age>.is_null())
                         .order_by(col<^^User::name>.asc())
                         .limit(10)
                         .all();

  // 1 件取得 (std::optional)
  if(const auto u = db.from<User>().where(col<^^User::email> == "alice@example.com").first()) std::println("found {}", u->name);

  // relation: 1 対多。ユーザーごとの投稿を 1 回の問い合わせで読む
  auto posts_by_user = db.children<^^Post::author_id>(users);  // User::id -> vector<Post>
  for(const auto& u : users)
    for(const auto& p : posts_by_user[u.id]) std::println("{}: {}", u.name, p.title);

  // relation: 多対 1。投稿から著者を引く
  const auto posts = db.from<Post>().all();
  auto authors = db.parents<^^Post::author_id>(posts);  // User::id -> User
  for(const auto& p : posts) std::println("{} by {}", p.title, authors.at(p.author_id).name);

  // join して、投稿のあるユーザーに絞る
  const auto writers = db.from<User>().inner_join<^^Post::author_id>().distinct().all();
  std::println("writers: {}", writers.size());

  // 更新と削除。transaction の中で例外が出ると全部戻る
  db.transaction([&] {
    alice.name = "Alice";
    db.save(alice);
    db.from<User>().where(col<^^User::id> == alice.id).update(col<^^User::age>.set(31));
    db.from<Post>().where(col<^^Post::title> == "second").remove();
  });

  // 生SQL。値は ? で渡す
  struct Count { std::int64_t n; };
  const auto count = db.query_as<Count>("SELECT COUNT(*) AS n FROM \"Post\" WHERE author_id = ?", alice.id);
  std::println("alice's posts: {}", count.at(0).n);
}

// ./app generate init で migration を作り、./app apply でテーブルを作り、./app seed で demo を実行する
int main(int argc, char** argv) {
  return orm::migrate::cli<User, Post>(argc, argv, orm::Dialect::sqlite, [] { return orm::sqlite("app.db"); },
                                       {.dir = "migrations", .seed = demo});
}
```

## 機能

- SQLite、PostgreSQL、MySQL / MariaDB
- 型付きの CRUD、upsert、join、集計。未 join の列や型違いはコンパイルエラー
- relation の読み込み、多対多、nested write
- transaction (入れ子、isolation、retry)、接続プール、async
- migration の生成、適用、rollback。既存 DB からの struct 生成と drift 検査
- 生SQL (コンパイル時の定数だけを受ける)

## ドキュメント

| 文書 | 内容 |
| --- | --- |
| [使い方](docs/usage.md) | 接続、CRUD、relation、transaction、migration、型、本番での注意点 |
| [API リファレンス](docs/api_reference.md) | 公開 API と互換性の方針 |
| [実装](docs/implementation.md) | 内部構造、詳しい挙動と制限、テスト |
| [他のライブラリとの比較](docs/comparison.md) | 機能、セキュリティ、テスト手法の比較 |
| [ベンチマーク](docs/benchmark.md) | 速さ、同時実行、ビルド時間 |
