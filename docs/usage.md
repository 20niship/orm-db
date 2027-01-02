# 使い方

導入は [README](../README.md#導入) を参照。

## 導入の詳細

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-16 -DCMAKE_C_COMPILER=gcc-16 -DORM_WITH_POSTGRES=ON
cmake --build build && ctest --test-dir build
```

```cmake
find_package(orm 0.1 REQUIRED COMPONENTS sqlite postgres)  # COMPONENTS は省ける
target_link_libraries(app PRIVATE orm::orm)
```

install する場合は `cmake --install build --prefix /opt/orm` を実行し、利用側は `-DCMAKE_PREFIX_PATH=/opt/orm` を指定して同じ GCC でビルドする。`add_subdirectory` や FetchContent でソースから使うこともできる (include path は `src/`)。

`orm::orm` を link すると本体と有効にした全 driver が使える。必要な driver だけにする場合は `orm::sqlite`、`orm::postgres`、`orm::mysql` を link する。

| フラグ | 既定 | 使い方 |
| --- | --- | --- |
| `ORM_WITH_SQLITE` | ON | `-DORM_WITH_SQLITE=OFF` で無効化 |
| `ORM_FETCH_SQLITE` | OFF | `-DORM_FETCH_SQLITE=ON` |
| `ORM_WITH_POSTGRES` | OFF | `-DORM_WITH_POSTGRES=ON` |
| `ORM_WITH_MYSQL` | OFF | `-DORM_WITH_MYSQL=ON` |
| `ORM_FETCH_MARIADB` | OFF | `-DORM_FETCH_MARIADB=ON` |

## 使い方

struct を定義し、`generate` と `apply` でテーブルを作ってから、型付き API で操作する。

### スキーマ定義

```cpp
#include "orm/db.hpp"
#include "orm/migrate.hpp"
#include "drv/sqlite/driver.hpp"
using namespace std::chrono;

enum class Role { member, admin };

struct User {
  [[=orm::primary_key, =orm::auto_increment]] std::int64_t id;
  [[=orm::unique, =orm::max_length(255)]] std::string email;
  std::string name;
  std::optional<std::string> bio;                                 // optional = NULL 可
  Role role;
  sys_time<microseconds> created_at;
  orm::Decimal<12, 2> balance;
  orm::Uuid public_id;
  orm::Json settings;
};

struct [[=orm::composite_unique("author_id,title")]] Post {
  [[=orm::primary_key, =orm::auto_increment]] std::int64_t id;
  [[=orm::references(^^User::id, orm::OnDelete::cascade), =orm::index]]
  std::int64_t author_id;
  std::string title;
};

struct Tag {
  [[=orm::primary_key, =orm::auto_increment]] std::int64_t id;
  std::string name;
};
struct Team;  // 循環 FK: 後で定義する struct は、型と列名で参照する
struct Player {
  [[=orm::primary_key, =orm::auto_increment]] std::int64_t id;
  [[=orm::references(^^Team, "id")]] std::optional<std::int64_t> team_id;
};
struct Team {
  [[=orm::primary_key, =orm::auto_increment]] std::int64_t id;
  [[=orm::references(^^Player::id)]] std::optional<std::int64_t> captain_id;
};
struct UserTag {  // 多対多の中間テーブル
  [[=orm::primary_key, =orm::references(^^User::id, orm::OnDelete::cascade)]] std::int64_t user_id;
  [[=orm::primary_key, =orm::references(^^Tag::id, orm::OnDelete::cascade)]] std::int64_t tag_id;
};
```

### 接続

```cpp
#include "drv/postgres/driver.hpp"  // orm::postgres を使う場合
#include "drv/mysql/driver.hpp"     // orm::mysql を使う場合

orm::Db db(orm::sqlite("app.db"));
orm::postgres("postgresql://app@db.example.com/app?sslmode=verify-full");
orm::mysql({.host = "db.example.com", .user = "app", .password = pw,
            .database = "app", .ssl_ca = "/etc/ssl/db-ca.pem"});

orm::Pool pool([] { return orm::sqlite("app.db"); }, 8);
auto conn = pool.acquire();              // 破棄すると返却
auto conn2 = pool.acquire(seconds(3));   // 3 秒で空かなければ例外
```

### CRUD

```cpp
using orm::col;
// Json の既定値は空文字列で有効な JSON ではないので、指定する。
User u = db.insert(User{.email = "a@example.com", .name = "alice", .settings = orm::Json{"{}"}});

auto users = db.from<User>()
                 .where(col<^^User::name>.starts_with("a") && col<^^User::id> > 0)
                 .order_by(col<^^User::id>.desc())
                 .limit(10)
                 .all();

db.from<User>().where(col<^^User::id> == u.id).update(col<^^User::name>.set("bob"));
db.save(u);
db.from<Post>().where(col<^^Post::author_id> == u.id).remove();  // where がないと例外

db.insert_many(rows);                                             // まとめて挿入する。全体が 1 transaction
db.upsert(u, orm::on_conflict<^^User::email>().update<^^User::name>());
db.upsert(u, orm::on_conflict<^^User::email>().do_nothing());
```

### join と集計

```cpp
struct Ranking { std::int64_t user_id; std::int64_t posts; };

auto ranking = db.from<User>()
    .left_join<^^Post::author_id>()
    .where(col<^^User::role> == Role::member)
    .group_by(col<^^User::id>)
    .having(orm::count(col<^^Post::id>) > 0)
    .select<Ranking>(col<^^User::id>.as<^^Ranking::user_id>(),
                     orm::count(col<^^Post::id>).as<^^Ranking::posts>());

auto names = db.from<User>().distinct().select_column(col<^^User::name>);
auto authors = db.from<User>().inner_join<^^Post::author_id>().where(col<^^Post::title> == "x").distinct().all();  // vector<User>
```

### relation

```cpp
auto authors = db.parents<^^Post::author_id>(posts);    // id -> User
auto by_user = db.children<^^Post::author_id>(users);   // id -> vector<Post>

auto tags = db.related<^^UserTag::user_id, ^^UserTag::tag_id>(users);  // id -> vector<Tag>
db.connect<^^UserTag::user_id, ^^UserTag::tag_id>(user, tag);          // 重複は何もしない
db.disconnect<^^UserTag::user_id, ^^UserTag::tag_id>(user, tag);       // 削除した行数
auto [saved, saved_posts] = db.create_with<^^Post::author_id>(
    User{.email = "b@example.com", .name = "bob", .settings = orm::Json{"{}"}},
    std::vector{Post{.title = "first"}});
```

### transaction、エラー、ログ

```cpp
db.transaction([&] {
  db.insert(u1);
  db.transaction([&] { db.insert(u2); });  // 入れ子は SAVEPOINT
});

db.transaction({.isolation = orm::Isolation::serializable, .retries = 3},
               [&] { db.from<User>().where(col<^^User::id> == 1).for_update().first(); });
db.set_statement_timeout(seconds(5));  // 0 で解除。transaction の外で呼ぶ

try { db.insert(dup); }
catch (const orm::UniqueViolation&) { /* 他に ForeignKeyViolation, SerializationFailure, ConnectionError */ }

db.on_query = [](const orm::QueryEvent& e) { log(e.sql, e.elapsed, e.rows, e.failed); };
```

`retries` を使う関数は複数回実行されるので、DB の外に副作用を持たせない。`Db` と接続は、同時に 1 スレッドだけが使う。複数スレッドでは `Pool` から 1 本ずつ取る。

### 生SQL

```cpp
struct Stat { std::int64_t n; };
auto s = db.query_as<Stat>("SELECT COUNT(*) AS n FROM \"User\" WHERE id > ?", 0);
db.query(orm::unsafe_sql(built_sql), value);  // 実行時に組み立てる場合のみ
```

### async

```cpp
orm::AsyncDb adb(pool, 4);  // worker 4 本

orm::Task<std::vector<User>> load() {
  co_return co_await adb.run([](orm::Db& db) { return db.from<User>().all(); });
}
auto users = orm::sync_wait(load());
```

`#include "orm/async.hpp"` で使う。`Pool` は `AsyncDb` より長生きさせ、`Db&` は `run` に渡した関数の中だけで使う。その他の守ることは [実装](implementation.md#async) を参照。

### migration の CLI

```cpp
int main(int argc, char** argv) {
  const auto connect = [] { return orm::sqlite("app.db"); };
  return orm::migrate::cli<User, Post, Tag, UserTag>(
      argc, argv, orm::Dialect::sqlite, connect,
      {.dir = "migrations", .seed = [](orm::Db& db) { db.insert(Tag{.name = "c++"}); }});
}
```

| コマンド | 状態 | 内容 |
| --- | --- | --- |
| `generate <name> [--allow-destructive]` | 済 | 差分の `up.sql` と `down.sql` を作る |
| `apply` | 済 | 未適用分を適用する |
| `status` | 済 | 適用状況を表示する |
| `rollback [--allow-data-loss]` | 済 | 直前の 1 件を戻す。データが消える場合はフラグが必要 |
| `pull <dir>` | 済 | 既存 DB から `<dir>/models.hpp` を出力する |
| `baseline [--allow-drift]` | 済 | 最初の migration を実行せず適用済みにする。履歴が空のときだけ |
| `drift` | 済 | 実 DB と snapshot の違いを表示する。違いがあれば終了コード 1 |
| `seed` | 済 | `CliOptions::seed` を 1 transaction で呼ぶ。失敗すると何も残らない (MySQL の DDL は暗黙に commit するので、行の操作だけを行う) |

列の rename は `[[=orm::renamed_from("name")]]` を付けると RENAME COLUMN になる。rename 先の名前がすでにある場合 (列 `a` を削除して `b` を `a` にするなど) は生成しないので、先の migration で削除する。C++ の名前にできない列は `[[=orm::column("user-id")]]` で対応する。

複合 index は struct に `orm::composite_index("a,b")` または `orm::composite_unique("a,b")` を付ける。何個でも付けられる。指定するのは DB の列名で、空白は入れない。存在しない列名はコンパイルエラーになる。

enum の列挙子の削除や、既存の列に CHECK を付ける変更は、既存の行で失敗しうるので `--allow-destructive` が必要である。

### 型

| C++ の型 | SQLite | PostgreSQL | MySQL / MariaDB | 使い方 |
| --- | --- | --- | --- | --- |
| `bool`, 整数, `double`, `std::string`, `Blob` (済) | INTEGER / REAL / TEXT / BLOB | BOOLEAN, BIGINT, TEXT, BYTEA など | BOOLEAN, BIGINT, LONGTEXT, LONGBLOB など | そのままメンバにする |
| `std::chrono::sys_time<microseconds>` | TEXT | TIMESTAMPTZ | DATETIME(6) | UTC の時刻。年は 1〜9999 |
| `std::chrono::local_time<microseconds>` | TEXT | TIMESTAMP | DATETIME(6) | タイムゾーンなし |
| `std::chrono::year_month_day` | TEXT | DATE | DATE | 日付 |
| `std::chrono::microseconds` | TEXT | TIME | TIME(6) | 時刻 |
| `enum class` | TEXT + CHECK | TEXT + CHECK | VARCHAR + CHECK | 列挙子の名前を保存。未知の値は例外 |
| `orm::Decimal<P,S>` (P は 18 以下) | INTEGER (10^S 倍) | NUMERIC(P,S) | DECIMAL(P,S) | `Decimal<12,2>::parse("10.50")` |
| `orm::Uuid` | TEXT | UUID | CHAR(36) | `Uuid::v7()`、`Uuid::parse(s)` |
| `orm::Json` | TEXT | JSONB | JSON | `Json{R"({"a":1})"}` |

`std::chrono` の型は `std::chrono::microseconds` の精度で指定する。`NULL` を許す列は `std::optional` にする。独自の型は `orm::Codec<T>` を特殊化し、`type` (`orm::Type`)、`encode`、`decode` を定義して追加する。

### prepared statement の再利用

接続ごとに最大 64 個を再利用する。`db.set_statement_cache(0)` で無効にする。PgBouncer の transaction pooling (1.21 より前) を挟む場合は無効にする。

## 本番で使う前に

### セキュリティ

値は常に bind し、生SQL はコンパイル時の定数だけを受ける。次は利用側で対策する。

- **mass assignment**: request の JSON を model にそのまま詰めて `insert` / `save` / `upsert` しない。許可する項目だけコピーする。
- **TLS**: PostgreSQL は `sslmode=verify-full`、MySQL は `ssl_ca` を指定する。指定しないと検証されない。
- **権限**: アプリ用の DB ユーザーには DDL を与えず、migration は別ユーザーで実行する。
- **認可**: 行単位の権限は `where` で自分で絞る。
- **エラー文**: 値を含むサーバーのエラー文 (MySQL の重複キー、各 DB の型や値の誤り) は定型文に置き換える。テーブル名、列名、制約名は含むので、利用者にそのまま返さない。
- **`default_sql` と `like`**: `default_sql` は SQL そのもの。`like` に利用者入力を渡すと wildcard が効く。

### 注意点

- `migrate::apply()` は transaction 内では例外になる。
- 値が変わる数値の変換 (`col<^^User::id> == 1.5`、`int64_t` の値と `int` の列の比較や `set`) はコンパイルエラーになる。
- NULL は昇順で先頭、降順で末尾に並ぶ (PostgreSQL では `NULLS FIRST` / `NULLS LAST` を付けて揃える)。生SQL の並びは DB の既定のままになる。
- 文字列の `==`、unique 制約、`like` の大文字小文字の扱いは DB で異なる。MySQL / MariaDB の既定の照合順序は `==` と unique でも区別しない。
- PostgreSQL は文が失敗した transaction を続けられない。例外を握りつぶして進んでも `transaction()` は最後に例外を投げる。失敗を許す場合は内側の `transaction()` で囲む。
- MySQL / MariaDB は deadlock で transaction 全体を rollback する。transaction 内で例外を握りつぶさない。
- 対象が MySQL なら、本物の MySQL サーバーでテストを通す。
- DB を手で変更したずれ (drift) は `drift` で確認する。比べない項目は[実装](implementation.md#既存-db-の取り込みと-drift)を参照。
- MySQL の DDL は rollback できない。migration は適用前に複製の DB で試し、バックアップを取る。
- GCC 16 の reflection は新しい機能なので、コンパイラの版を固定する。

### 対象外

- GUI (Studio)
- Windows (未検証)
- self join、サブクエリ、UNION、window 関数 (生SQL で書く)
- 複合 FK、19 桁以上の Decimal
- read replica への振り分け、async の cancel、DB の非同期プロトコル
