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

## 最小の例

```cpp
#include <print>
#include "orm/db.hpp"
#include "orm/migrate.hpp"
#include "drv/sqlite/driver.hpp"

struct User {
  [[=orm::primary_key, =orm::auto_increment]] std::int64_t id;
  [[=orm::unique, =orm::max_length(255)]] std::string email;
  std::string name;
};

// app generate init で migration を作り、app apply で適用し、app seed で下の処理を実行する。
int main(int argc, char** argv) {
  using orm::col;
  return orm::migrate::cli<User>(argc, argv, orm::Dialect::sqlite, [] { return orm::sqlite("app.db"); },
      {.dir = "migrations", .seed = [](orm::Db& db) {
         db.insert(User{.email = "a@example.com", .name = "alice"});
         for(const auto& u : db.from<User>().where(col<^^User::name>.starts_with("a")).all()) std::println("{}", u.email);
       }});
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
