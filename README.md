# orm-db: C++26 reflection を使う ORM

C++26 reflection を使う Prisma 風の ORM。使い方、API リファレンス、互換性の方針に加えて、既存 OSS の調査 (2026-12-31 時点)、設計、テスト戦略、実装の経緯をまとめる。

他の ORM との速さ、同時実行、ビルド時間の比較は [docs/benchmark.md](docs/benchmark.md) にある。

## 既存 OSS の機能一覧

GUI (Studio) を除く機能を実装した。0.1.0 で使えるのは型付きクエリ (join・集計・upsert を含む)、relation の読み込み、transaction、接続プール、生SQL、クエリログとエラー分類、migration の生成と適用、日時・Decimal・UUID・JSON・enum 型、複合 index / unique、多対多と nested write、rollback、主キー変更、循環 FK、既存 DB からの struct 生成 (pull)、baseline、drift、seed、async、`find_package(orm)` での利用。

| ツール | 言語 | 確認した版 | 位置づけ | スキーマの書き方 | migration |
| --- | --- | --- | --- | --- | --- |
| [Prisma](https://www.prisma.io/changelog) | TypeScript | ORM 8 GA (2026-12-25、PostgreSQL) | ORM + 周辺サービス | 専用スキーマ言語 / TS | plan を生成して適用。削除か rename かを確認する |
| [SeaORM](https://www.sea-ql.org/blog/2026-07-27-sea-orm-2.0/) | Rust | 2.0.0 (2026-07-20) | async ORM | Rust の entity | entity-first の sync と migration crate |
| [SQLAlchemy](https://docs.sqlalchemy.org/en/21/changelog/migration_21.html) + [Alembic](https://alembic.sqlalchemy.org/en/latest/autogenerate.html) | Python | 2.1.10 / 1.20.1 | SQL toolkit + ORM | Python class | autogenerate (DB と比較) |
| [Drizzle](https://github.com/drizzle-team/drizzle-orm/security/advisories/GHSA-gpj5-g38j-94v9) | TypeScript | 0.45 系 / 1.0 beta・RC | 薄い ORM | TS | drizzle-kit |
| [sqlx](https://github.com/transact-rs/sqlx) | Rust | 0.9 | ORM ではない toolkit | SQL | SQL ファイルを埋め込み |
| [GORM](https://gorm.io/docs/) | Go | 版は未確認 | ORM | struct + tag | AutoMigrate |
| [ent](https://entgo.io/docs/getting-started/) | Go | 版は未確認 | コード生成 ORM | Go の schema | 自動 / Atlas で versioned |
| [ODB](https://www.codesynthesis.com/products/odb/) | C++ | 2.6.0 (2026-07-28) | ORM (専用コンパイラ) | `#pragma db` | schema evolution |
| [sqlpp23](https://github.com/rbock/sqlpp23) | C++23 | 版は未確認 | 型安全 SQL DSL | テーブル定義ヘッダ | なし (確認ページ上) |
| 本ライブラリ | C++26 | 0.1.0 | ORM + migration | struct + annotation | snapshot 差分から SQL 生成 |

### 機能ごとの対応

○ は対応、△ は一部、× は未対応、— は未調査。他ツールの欄は一般的な知識を含む概略である。本ライブラリの欄の「済」は現行コードで動くものを示す。

| 機能 | Prisma | SeaORM | SQLAlchemy | 本ライブラリ | 使い方 (API) | 内部実装 |
| --- | --- | --- | --- | --- | --- | --- |
| SQLite / PostgreSQL / MySQL | ○ (8 は PostgreSQL が先行) | ○ | ○ | 済 | `orm::sqlite(path)`、`orm::postgres(conninfo)`、`orm::mysql(cfg)` | `Driver` を実装した 3 class。CMake フラグで選ぶ |
| 型付き CRUD・filter・並び替え・paging | ○ | ○ | ○ | 済 | `db.from<User>().where(col<^^User::id> > 0).limit(10).all()` | reflection で列を列挙し、`Frag` に SQL 断片と bind 値を積む |
| バッチ insert | ○ | ○ | ○ | 済 | `db.insert_many(rows)` | SQLite は 1 行ずつ、他は最大 1000 行の複数行 `VALUES`。1 transaction |
| upsert | ○ | ○ | ○ | 済 | `db.upsert(u, orm::on_conflict<^^User::email>().update<^^User::name>())` | `ON CONFLICT` / `ON DUPLICATE KEY UPDATE` |
| join・集計・group by | ○ | ○ | ○ | 済 | `.left_join<^^Post::author_id>().group_by(...).select<Row>(...)` | `Expr` が参照テーブルの型を持ち、未 join はコンパイルエラー |
| relation の eager load | ○ | ○ | ○ | 済 | `db.parents<^^Post::author_id>(posts)`、`db.children<^^Post::author_id>(users)` | キーを集めて `IN` で 500 件ずつ読む |
| 多対多・nested write | ○ | ○ | ○ | 済 | `db.related<^^UserTag::user_id, ^^UserTag::tag_id>(users)`、`db.create_with<^^Post::author_id>(user, posts)` | 中間テーブルと相手を `IN` で読む。親の採番 id を子の FK に入れる |
| transaction と入れ子 | ○ | ○ | ○ | 済 | `db.transaction([&] { ... })` | 深さを数え、入れ子は `SAVEPOINT`。isolation と retry を指定できる |
| 接続プール | ○ | ○ | ○ | 済 | `auto db = pool.acquire();` | mutex と condition\_variable。壊れた接続と、生SQL で transaction を開いたまま返された接続は捨てる。取得 timeout あり |
| async | ○ | ○ | ○ | 済 | `co_await adb.run([](orm::Db& db) { ... })` | worker thread と `Pool` の上の coroutine |
| 生SQL | ○ | ○ | ○ | 済 | `db.query("SELECT ... WHERE id = ?", id)` | `consteval` の `Sql` 型。実行時文字列は `unsafe_sql` |
| migration の生成と適用 | ○ | ○ | ○ (Alembic) | 済 | `app generate <name>`、`app apply` | 直前の snapshot との差分から SQL を生成 |
| down migration | △ | ○ | ○ | 済 | `app rollback` | 生成時に `down.sql` も作る |
| 主キー変更・循環 FK | — | — | — | 済 | struct を変えて `generate` | SQLite は作り直し、他は制約の付け替え |
| 既存 DB の introspection | ○ | ○ | ○ | 済 | `app pull`、`app baseline`、`app drift` | 各 DB の catalog を `Schema` に変換 |
| seed | ○ | △ | × | 済 | `app seed` | 利用者の関数を transaction 内で呼ぶ |
| 日時・Decimal・UUID・JSON・enum 型 | ○ | ○ | ○ | 済 | struct のメンバの型にする | `Codec<T>` が `Value` と相互変換 |
| 複合 index / unique | ○ | ○ | ○ | 済 | `struct [[=orm::composite_unique("a,b")]] T` | `Table` に index 定義の一覧を持つ |
| クエリログ・エラー分類 | ○ | ○ | ○ | 済 | `db.on_query = ...`、`catch (const orm::UniqueViolation&)` | `Db` で計測し、driver が各 DB のエラーコードを変換 |
| GUI (Studio) | ○ | △ | × | 対象外 | — | — |

## 各 OSS の詳細と取り入れた点

### Prisma

[2026-12-25 に ORM 8 が PostgreSQL 向けに GA](https://www.prisma.io/changelog) になった。[ORM 8 の migration](https://www.prisma.io/changelog/2026-10-09) は、消えるモデルや列が削除か rename かを確認する。CI では `--rename` / `--delete` で明示する。取り入れた点: 破壊的変更は明示の許可がないと生成しない。rename は `renamed_from` で指定する。

### SeaORM 2.0

[entity を手書きし、`sync` で DB に反映する entity-first](https://www.sea-ql.org/blog/2026-07-27-sea-orm-2.0/) が加わった。型付きの列 (`COLUMN.name.contains`) で誤った型の値をコンパイル時に弾く。RBAC や同期 API もある。取り入れた点: 列ごとの型付き条件式。

### SQLAlchemy 2.1 と Alembic

[2.1 は Python 3.11 以降が必須で、t-string 対応や CREATE VIEW を追加した](https://docs.sqlalchemy.org/en/21/changelog/migration_21.html)。[Alembic の autogenerate](https://alembic.sqlalchemy.org/en/latest/autogenerate.html) はテーブルや列の rename を検出できず、drop と add になる。匿名制約や sequence も検出しない。

### sqlx

[ORM ではなく SQL toolkit](https://github.com/transact-rs/sqlx)。`query!` はコンパイル時に DB へ照会して型を検査する。runtime の `query()` は `bind` で値を渡す。

### GORM と ent

[GORM](https://gorm.io/docs/) は association、hook、upsert、read/write 分割など機能が広い。[ent](https://entgo.io/docs/getting-started/) は Go の schema 定義からコードを生成し、graph 的に辿れる。

### C++ の既存ライブラリ

[ODB](https://www.codesynthesis.com/products/odb/) は成熟した ORM で、専用コンパイラで `#pragma` からコードを生成する。[sqlpp23](https://github.com/rbock/sqlpp23) は型安全な SQL DSL。C++26 reflection を使う ORM は、実験的な [cxx26-tiny-orm](https://github.com/ribomation/cxx26-tiny-orm) が見つかった程度だった。

## セキュリティ: 既存 OSS の対処と本ライブラリ

事故は通常の bind 付きクエリより、識別子・生SQL・自由な filter といった抜け道で起きている。

| 脅威 | 既存 OSS の状況 | 本ライブラリの対処 | 使い方 (API) | 内部実装 |
| --- | --- | --- | --- | --- |
| 値の SQL injection | 各 ORM とも bind が基本。[GORM は `Order`・`Raw`・`Table` などが escape しないと明記](https://gorm.io/docs/security.html) | 値は常に bind (済) | `col<^^User::name> == input` | `Frag` が値を別の配列に持ち、SQL には `?` だけを置く |
| 識別子の injection | [Drizzle は識別子の escape 漏れで CVE-2026-39356 (High)](https://github.com/drizzle-team/drizzle-orm/security/advisories/GHSA-gpj5-g38j-94v9)。0.45.2 で修正 | 列名は reflection 由来のみ (済) | 文字列で列名を渡す API はない | `quote_ident` が引用符を二重化する |
| 生SQL の文字列連結 | Prisma は危険な API を `...Unsafe` と命名。sqlx は `bind` を使う | 定数だけを受ける (済) | `db.query("... ?", x)`、例外的に `orm::unsafe_sql(s)` | `Sql` の constructor が `consteval` |
| 複文の実行 (stacked query) | DB と driver の設定しだい | 1 呼び出し 1 文 (済) | 設定は不要 | SQLite は残りの文を検査、PostgreSQL は `PQexecParams`、MySQL は multi-statement 無効 |
| ORM leak (filter を利用者が組み立てて秘密列を推測) | [Django で実例が解説されている](https://www.elttam.com/blog/plormbing-your-django-orm/)。[Prisma も同様](https://www.elttam.com/blog/plorming-your-primsa-orm)。対策は許可リスト | request をそのまま filter にする API がない (済。join でも同じ) | 条件は C++ のコードで組み立てる | 列は `col<^^T::m>` のコンパイル時指定 |
| LIKE の wildcard 注入 | 多くは利用者側で escape | `%` `_` を escape する (済) | `col<^^User::name>.contains(input)` | `ESCAPE '!'` を付ける |
| 全件 update / delete の事故 | Prisma は `updateMany` などを明示的に呼ぶ | `where` がなければ例外 (済) | 全件は `.all_rows().remove()` | 実行前に条件の有無を検査する |
| migration でのデータ消失 | Prisma 8 は削除か rename かを確認 | 破壊的変更は許可制 (済) | `--allow-destructive`、`rollback --allow-data-loss` | 差分計算が破壊的な変更を別の一覧にする |
| migration の同時実行・改変 | 一般に履歴テーブル・checksum・lock で防ぐ | 同じ方式 (済) | `app apply` | SQLite は `BEGIN IMMEDIATE`、他は advisory lock |
| 既存 DB 由来の名前によるコード注入 | — | 生成コードに不正な名前を書かない (済) | `app pull` の警告を確認する | C++ の識別子として検査し、文字列は escape する。DEFAULT は定数だけを解析して書き直す |
| エラーやログからの漏洩 | 利用者側の設定に依存 | `QueryEvent` に bind 値を含めない (済) | `db.on_query` | PostgreSQL は行の値を含む DETAIL を返さない |

### 利用側で必要な対策

- **mass assignment**: request の JSON を model にそのまま詰めて `insert` / `save` / `upsert` しない。許可する項目だけコピーする。
- **TLS**: PostgreSQL は `sslmode=verify-full`、MySQL は `ssl_ca` を指定する。指定しないと検証されない。
- **権限**: アプリ用の DB ユーザーには DDL を与えず、migration は別ユーザーで実行する。
- **認可**: 行単位の権限は `where` で自分で絞る。
- **エラー文**: 値を含むサーバーのエラー文 (MySQL の重複キー、各 DB の型や値の誤り) は定型文に置き換える。テーブル名、列名、制約名は含むので、利用者にそのまま返さない。
- **`default_sql` と `like`**: `default_sql` は SQL そのもの。`like` に利用者入力を渡すと wildcard が効く。

## 実装方法

コード生成は使わず、C++26 の静的 reflection と annotation で struct を直接スキーマにする。本体は `src/orm/`、DB ごとの実装は `src/drv/` に置き、template でない実装は `.cpp` に分けている。GCC 16 の `-freflection` が必要。

層は上から順に、スキーマ (reflection)、クエリ (`Frag`)、`Db`、`Driver` の 4 つである。上の層は下の層だけを使う。DB ごとの違いは `Driver` と DDL 生成に閉じ込める。

### 型の対応 (済)

| C++ の型 | SQLite | PostgreSQL | MySQL / MariaDB | 使い方 | 内部実装 |
| --- | --- | --- | --- | --- | --- |
| `bool`, 整数, `double`, `std::string`, `Blob` (済) | INTEGER / REAL / TEXT / BLOB | BOOLEAN, BIGINT, TEXT, BYTEA など | BOOLEAN, BIGINT, LONGTEXT, LONGBLOB など | そのままメンバにする | `Codec<T>` が変換する |
| `std::chrono::sys_time<microseconds>` | TEXT | TIMESTAMPTZ | DATETIME(6) | UTC の時刻。年は 1〜9999 | 接続時に session を UTC にする |
| `std::chrono::local_time<microseconds>` | TEXT | TIMESTAMP | DATETIME(6) | タイムゾーンなし | 変換せずに保存する |
| `std::chrono::year_month_day` | TEXT | DATE | DATE | 日付 | 不正な日付は例外 |
| `std::chrono::microseconds` | TEXT | TIME | TIME(6) | 時刻 | 0 以上 24 時間未満。範囲外は例外 |
| `enum class` | TEXT + CHECK | TEXT + CHECK | VARCHAR + CHECK | 列挙子の名前を保存。未知の値は例外 | reflection で名前と相互変換 |
| `orm::Decimal<P,S>` (P は 18 以下) | INTEGER (10^S 倍) | NUMERIC(P,S) | DECIMAL(P,S) | `Decimal<12,2>::parse("10.50")` | int64 の固定小数点。double を経由しない |
| `orm::Uuid` | TEXT | UUID | CHAR(36) | `Uuid::v7()`、`Uuid::parse(s)` | 16 byte を保持し小文字の文字列で受け渡す |
| `orm::Json` | TEXT | JSONB | JSON | `Json{R"({"a":1})"}` | 文字列を保持し、検証は DB に任せる。SQLite は CHECK (`json_valid`) を付ける |

`std::chrono` の型は `std::chrono::microseconds` の精度で指定する。`NULL` を許す列は `std::optional` にする。独自の型は `orm::Codec<T>` を特殊化し、`type` (`orm::Type`)、`encode`、`decode` を定義して追加する。

注意する点は次のとおり。

- SQLite の `Decimal` は生SQL では 10^S 倍の整数に見える。`default_sql` も 10^S 倍の値を書く。型や S を変える migration は SQLite では生成できない (値の意味が変わるため、例外になる)。
- SQLite の日時は `YYYY-MM-DD HH:MM:SS[.ffffff]` の TEXT で、端数が 0 なら小数部を省く。
- `DATETIME(6)` の列に `CURRENT_TIMESTAMP` の DEFAULT を付けるには、MySQL では `default_sql("CURRENT_TIMESTAMP(6)")` が必要である (MariaDB はなくてもよい)。SQLite はこの書き方を受け付けない。
- `Json` は PostgreSQL と MySQL が表記 (空白など) を整えるので、読み戻した文字列が一致するとは限らない。MySQL の `JSON` 列は `==` で文字列と比較できない場合がある。
- `Uuid::v7()` の乱数は `std::random_device` を使う。推測されたくない ID に使う場合は、環境の乱数源を確認する。
- `enum class` の列挙子の名前を変えると、古い名前の削除と新しい名前の追加になる。使っている行があると `apply` が失敗するので、先にデータを移す。
- MySQL は index の長さに上限 (3072 byte) があるので、複合 index の文字列の列には `max_length` を付ける。

### クエリと relation (済)

- **join**: `inner_join<Fk>()` と `left_join<Fk>()` は `references()` を持つメンバを指定する。参照元と参照先の片方がクエリにあれば、もう片方を足す。同じテーブルは 2 回 join できない。`Expr<T...>` が参照するテーブルの型を持ち、`where` / `having` / `order_by` / `select` は join 済みの型だけを受ける。列名は `"table"."column"` で出力する。
- **join した結果**: `all()` は `from<T>()` の `T` を返す。1 対多の join では同じ行が繰り返されるので、必要なら `distinct()` を付ける。join 先の列も読むときは `select<Row>` を使う。
- **集計**: `count` は `int64`、`sum` / `avg` / `min` / `max` は `std::optional` を返す (対象の行がなければ NULL)。整数の `sum` は `int64`、`Decimal<P,S>` は `Decimal<18,S>`、`avg` は整数と浮動小数の列だけで `double`。`min` / `max` は数値、`Decimal`、文字列、日時の列に使える。文字列の大小は DB の照合順序に従う。
- **射影**: `select<Row>` は `Row` の全メンバに式が 1 つずつ割り当たることと型の一致をコンパイル時に検査する。`left_join` で NULL になりうる列は `std::optional` で受ける (そうしないと実行時に例外)。
- **group by**: 選ぶ列は `group_by` に含める。PostgreSQL は含まれない列をエラーにするが、SQLite と MySQL は任意の行の値を返す。
- **upsert**: MySQL は衝突対象の列を指定できず、どの unique key でも発火する。MariaDB と MySQL で構文が違うので接続時に判別する。
- **insert_many**: struct で宣言していない自己参照の FK を持つテーブルでは、親の行を先に並べる (文を分けて挿入するため)。自動採番や DEFAULT で省く列が変わる行と、文字列と Blob が合計 4 MiB を超える分は、別の文に分ける。
- **行が要らない insert**: `insert` は採番値を含む行を読み戻す。行が要らなければ生SQL の `db.query("INSERT INTO tags (name) VALUES (?)", name)` も使える (採番値は構造体に書き戻されない)。SQLite で 1 件ずつ大量に入れる計測では、`insert` の数分の 1 の時間だった。
- **エラー分類**: SQLite は拡張結果コード、PostgreSQL は SQLSTATE、MySQL は errno を例外型に変換する。lock 待ちの超過と SQLite の busy も `SerializationFailure` になる。
- **キーの型**: `parents`、`children`、`related`、`connect`、`create_with` は、FK と参照先の整数の幅が同じでないとコンパイルエラーになる (切り詰めて別の行を返さないように)。
- **MySQL の insert**: DEFAULT に任せた列がある場合は、同じ transaction の中で主キーを使って読み直す (SELECT の権限が要る)。主キー自体を DEFAULT に任せた行と、主キーのないテーブルは、渡した値を返す。
- **多対多**: 中間テーブルは 2 つの FK を複合主キーにした struct である (違う形はコンパイルエラー)。`related` は中間テーブルと相手を `IN` で 500 件ずつ読むので、SQL の回数は行数に比例しない。相手の順序は不定である。`connect` は中間テーブルの FK の 2 列だけを挿入し、他の列は DB の DEFAULT になる。中間テーブルに複合主キー以外の unique 制約があると、MySQL / MariaDB ではその衝突も何もせずに終わる (他の DB は `UniqueViolation`)。
- **nested write**: `create_with` は親と子を 1 transaction で挿入する。子が持っていた FK の値は親のキーで上書きする。採番 id を返すため子は 1 行ずつ挿入するので、SQL の回数は子の数に比例する。
- **timeout**: PostgreSQL は `statement_timeout`、MariaDB は `max_statement_time`、MySQL は `max_execution_time` (SELECT だけに効く)、SQLite は progress handler を使う。SQLite の lock 待ち (5 秒) は中断できない。超えた文は `orm::Error` になる。
- **for_update**: SQLite では何もしない。PostgreSQL は `left_join`、`distinct`、`group_by`、集計との併用をエラーにする。

### migration (済)

1. `generate`: struct のスキーマと直前の snapshot を比較する。DB 接続は不要。
2. `migrations/NNNN_name/` に `up.sql`、`down.sql`、`schema.snapshot` を書く。`down.sql` は逆向きの差分で、rename は逆向きの RENAME になる。
3. `apply`: lock を取り、未適用分を順に実行して履歴テーブルに記録する。適用済みより前の名前の migration が残っている場合は、何も実行しない。
4. `rollback`: 最後に適用した migration の `down.sql` を実行して、履歴から消す。`up.sql` と `down.sql` は `--> statement-breakpoint` の行より後ろの文だけを実行するので、その前に SQL があると拒否する。
5. `pull` と `baseline`: 既存 DB から struct を生成し、最初の migration を実行せずに適用済みにする。

- SQLite は列の型や FK を ALTER できないため、テーブルを作り直してデータを移す。
- MySQL の DDL は rollback できない。`apply` や `rollback` が途中で失敗すると、記録に残して以降を止める。
- 循環 FK は、PostgreSQL と MySQL ではテーブル作成後に制約を追加し、削除の前に外す。SQLite は作成文に含める。
- 主キーを変える場合は、関係する FK を外して付け直す。PostgreSQL の主キーの制約名は適用時に調べるので、snapshot には持たない。
- 主キーの変更は、既存の行 (重複や NULL) で失敗しうるので `--allow-destructive` が必要である。
- MySQL の migration の間は `NO_AUTO_VALUE_ON_ZERO` を付ける (AUTO_INCREMENT を付けるときに、既存の 0 が振り直されないようにする)。

#### 既存 DB の取り込みと drift

1. `app pull src/db` で `src/db/models.hpp` を作る。struct は `namespace pulled` に入り、全テーブルの `pulled::schema()` もできる。既存のファイルは上書きしない。表せない項目は警告になる。
2. 生成した struct を `orm::migrate::cli<pulled::User, ...>` に渡し、`app generate init` で最初の migration を作る (`up.sql` は実行しない)。
3. `app baseline` で適用済みにする。DB が `init` の snapshot と違う場合は、何も作らずに失敗する。違いを承知で進める場合は `--allow-drift` を付ける。

`drift` は、最後に適用した migration の snapshot と実 DB を、DB 上の表現 (列の型、NULL、DEFAULT、主キー、CHECK、FK、index) で比べる。違いがあれば表示して終了コード 1 を返す。DB は変えない。

- 読むのは、PostgreSQL は現在の schema、MySQL は現在の database である。view、trigger、生成列、部分 index と式の index、複合 FK、`enum class` 以外の CHECK は読まずに警告し、drift で比べない。
- SQLite はテーブルを作り直して変更するので、読まない項目 (trigger、生成列、部分 index と式の index、CHECK、複合 FK、`ON UPDATE`、`COLLATE`、`STRICT` など) がある DB の `baseline` は失敗する。`--allow-drift` で進めると、後の作り直しで失われる。
- 対応する型がない列は `std::string` として書き出し、drift は型の違いとして報告する。読み書きできるとは限らない。
- DEFAULT は数値、文字列、`true` / `false`、`CURRENT_TIMESTAMP` などの定数だけを書き出す。式は警告して省く。`default_sql` に式を書いた場合は、DB が式を書き換えるので drift が違いと判定することがある。
- index と制約の名前は比べない。ORM の命名 (`uq_テーブル_列`、`fk_テーブル_列`、`ck_テーブル_列` など) と違う名前は警告する。その index や制約を削除する後の migration は失敗する。
- 省いた列がある状態で `--allow-drift` を使うと、後の SQLite のテーブル作り直しでその列のデータが失われる。
- SQLite の driver は接続時に `journal_mode = WAL` にするので、`pull` や `baseline` でもファイルの journal mode は変わる (データとスキーマは変わらない)。

#### rollback の注意

- 戻るのはスキーマだけで、削除したデータは戻らない。削除した列やテーブルは空で作り直される。
- データが消えうる `down.sql` (列やテーブルの削除、型、主キー、NOT NULL、CHECK の変更) は、`--allow-data-loss` がないと実行しない。unique index や FK を付け直すだけの `down.sql` は、既存の行で失敗しうるがフラグを要求しない。判定は `down.sql` の先頭のコメントを使うので、手で文を足した場合は自分で確認する。
- 次の変更は戻せない。`down.sql` に理由が書かれ、`rollback` は何も変えずに止まる: DEFAULT のない NOT NULL 列の削除、rename 前の名前を別の列やテーブルに使う変更、SQLite の Decimal の型の変更を含むもの。
- 0.1.0 の phase 3 までに作った migration には `down.sql` がないので、戻せない。
- MySQL は主キーの変更などで途中まで適用して失敗すると、外した FK が戻らないまま残る。手で直すまで参照整合性は保たれないので、本番の前に同じデータの複製で試す。
- 削除した行の id は、採番の付け直し (主キー変更とその rollback) の後に再利用されうる。

### async (済)

固定数の worker thread が `Pool` から接続を取り、渡された関数を実行して接続を返してから、coroutine を worker 上で再開する。transaction は 1 つの関数内で完結させ、thread をまたがない。同時実行数は thread 数が上限で、cancel は対応しない。

`AsyncDb` の破棄は、投入済みの job と、その再開後に積まれた job がすべて終わるまで待つ。worker 自身から破棄した場合は自分を join せず、残りの job をその場で実行する。ただし `run` に渡した関数の中で破棄すると、その関数の接続は返っていないので、残りの job は接続を待って timeout しうる。

最適化なし (`-O0`) では、DB を待たずに終わる `Task` を 1 つの coroutine で数万回以上 `co_await` すると stack があふれる (`-O2` では起きない)。

### CMake で DB を切り替える (済)

`orm::orm` を link すると本体と有効にした全 driver が使える。必要な driver だけにする場合は `orm::sqlite`、`orm::postgres`、`orm::mysql` を link する (本体の `orm::core` も付いてくる)。ソースから使う場合の include path は `src/` である。

| フラグ | 既定 | 使い方 | 内部実装 |
| --- | --- | --- | --- |
| `ORM_WITH_SQLITE` | ON | `-DORM_WITH_SQLITE=OFF` で無効化 | `find_package(SQLite3)` |
| `ORM_FETCH_SQLITE` | OFF | `-DORM_FETCH_SQLITE=ON` | FetchContent (3.55.0、SHA256 固定) |
| `ORM_WITH_POSTGRES` | OFF | `-DORM_WITH_POSTGRES=ON` | `find_package(PostgreSQL)`。libpq は CMake 非対応のため FetchContent なし |
| `ORM_WITH_MYSQL` | OFF | `-DORM_WITH_MYSQL=ON` | pkg-config で libmariadb か mysqlclient |
| `ORM_FETCH_MARIADB` | OFF | `-DORM_FETCH_MARIADB=ON` | FetchContent (Connector/C v3.4.12) |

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

`retries` を使う関数は複数回実行されるので、DB の外に副作用を持たせない。`isolation` と `retries` は一番外側の transaction でだけ指定できる。SQLite は常に serializable である。

`on_query` は失敗した文でも呼ばれ、hook が投げた例外は捨てる。`e.sql` は hook の中でだけ有効で、bind 値は含まない (`unsafe_sql` に埋め込んだ値は含まれる)。`Pool` に返した接続は `on_query` と statement timeout が解除される。

DB が transaction を丸ごと rollback した後 (MySQL の deadlock など) は、以降の文が例外になる。PostgreSQL は transaction 内で失敗した文があると `COMMIT` できないので、失敗を捕まえて続ける場合は入れ子の `transaction` で囲む。

### prepared statement の再利用

引数のある文と、大文字の `SELECT ` で始まる文は、接続ごとに最大 64 個を再利用する (SQL の合計 1 MiB まで。256 KiB を超える文は対象外)。
`db.set_statement_cache(0)` で無効にする。

- PostgreSQL で PgBouncer の transaction pooling (1.21 より前) を挟むときは無効にする。
- PostgreSQL は、再利用する `SELECT` の列がすべて整数、`float8`、`bool`、文字列、`bytea`、JSON なら binary で受け取る。
- PostgreSQL では、引数のない `SELECT` は transaction の外でだけ再利用する。`'now'`、`'today'` などの literal を含む文は再利用しない。
- PostgreSQL は 5 回目以降の実行で汎用の実行計画を選ぶことがある。値の偏りが大きい列で遅くなる場合は無効にする。
- schema を変えた後の PostgreSQL では、接続ごとに最初の 1 回がエラーになることがある (次の実行で作り直す)。
- MariaDB では、列の数が変わった後に結果を返す文は、大文字の `SELECT ` で始まるものだけを再実行する。それ以外は実行した上でエラーになる。
- MySQL / MariaDB の `max_prepared_stmt_count` (既定 16382) はサーバー全体の上限なので、接続数 × 64 が超える場合は減らす。
- `Pool` では factory の中で設定する (返した接続の設定は次の利用者に引き継がれる)。

`Db` と接続は、同時に 1 スレッドだけが使う。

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

`#include "orm/async.hpp"` で使う。守ることは次のとおり。

- `Pool` は `AsyncDb` より長生きさせ、`Pool` の factory は複数の thread から呼べるようにする。
- `Task` は `co_await` か `sync_wait` に渡すまで実行しない。どちらも 1 回だけである。`fn` が参照で捕まえた変数は完了まで生かし、完了を待っている coroutine は破棄しない。
- `Db&` は `fn` の中だけで使う。`fn` から `Task` や `Query` を返すとコンパイルエラーになる。`Db&` を指すポインタも返さない。
- `co_await` の後の処理は worker で動く。長く止まる処理は、その間 worker を 1 本使う。
- 自作の coroutine から `co_await` する場合は、`initial_suspend` で止めてから再開する (`orm::Task` はそうする)。GCC 16 の生成コードは frame の参照数を atomic に扱わないので、`suspend_never` ですぐに始めると data race になる。
- `sync_wait` は worker で呼ぶと `orm::Error` になる。
- worker が接続の空きを待つ上限は 30 秒 (`AsyncDb` の第 3 引数) で、超えると `orm::Error` になる。`fn` の中で追加の接続を `pool.acquire()` すると、この上限が効かず止まりうる。
- 中断せずに終わる `Task` を 1 つの coroutine で大量に (100 万回など) 待つと、最適化なし (`-O0`) では stack を使い切る。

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

### ビルド

GCC 16.2 以降と CMake 3.30 以降が必要である。

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-16 -DCMAKE_C_COMPILER=gcc-16 -DORM_WITH_POSTGRES=ON
cmake --build build && ctest --test-dir build
```

対応するコンパイラは GCC だけで、MSVC と Clang では configure が失敗する。Windows は未検証・対象外。

fuzz テストは固定の seed で 1 parser あたり 20000 回実行する。長く、または別の入力で実行する場合は `ORM_FUZZ_ITERATIONS` と `ORM_FUZZ_SEED` を指定する。

### install して別のプロジェクトから使う

```sh
cmake --build build && cmake --install build --prefix /opt/orm
```

```cmake
find_package(orm 0.1 REQUIRED COMPONENTS sqlite postgres)  # COMPONENTS は省ける
target_link_libraries(app PRIVATE orm::orm)
```

利用側は `-DCMAKE_PREFIX_PATH=/opt/orm` を指定し、ライブラリと同じ GCC を使う。

- 使える target と `COMPONENTS` は、install したときに有効だった driver だけである。依存の SQLite3、PostgreSQL、libmariadb か mysqlclient は `find_package(orm)` が探す。場所の指定 (`PostgreSQL_ROOT`、`PKG_CONFIG_PATH` など) は利用側でも必要である。
- ヘッダは `include/orm-db/` に入り、`#include "orm/db.hpp"` の書き方はソースから使う場合と同じである。
- `ORM_FETCH_SQLITE=ON` の場合は SQLite も一緒に install する。`ORM_FETCH_MARIADB=ON` の場合は install できない。
- `ORM_INSTALL` は、このプロジェクトを直接ビルドする場合だけ ON になる。
- `add_subdirectory` や FetchContent でソースから使うこともできる。

テストの接続先は環境変数で指定する。指定先のテーブルは削除されるので、テスト専用の DB を使う。

| 環境変数 | 内容 |
| --- | --- |
| `ORM_TEST_PG` | PostgreSQL の接続文字列 (key=value 形式) |
| `ORM_TEST_MYSQL_HOST` / `ORM_TEST_MYSQL_SOCKET` | MySQL / MariaDB の接続先。`_PORT`、`_USER`、`_PASSWORD` も指定できる |
| `ORM_TEST_REQUIRE_ALL` | 有効な driver の接続先がなければ失敗させる |
| `ORM_TEST_PG_DML` | DDL の権限がないユーザーの接続文字列。`public` schema の USAGE だけを与える |
| `ORM_TEST_MYSQL_DML_USER` / `_PASSWORD` | `orm_test` の SELECT、INSERT、UPDATE、DELETE だけを持つユーザー。接続先は `ORM_TEST_MYSQL_HOST` などと同じ |
| `ORM_TEST_TLS` | 信頼できない証明書の拒否テストを実行する (サーバー側の TLS が必要)。MySQL は TCP で接続し、`ORM_TEST_MYSQL_TLS_USER` / `_PASSWORD` で別ユーザーにできる |
| `ORM_TEST_PG_CA` / `ORM_TEST_MYSQL_CA` | サーバー証明書を署名した CA。指定すると、この CA での成功とホスト名の不一致の拒否も確認する。証明書は `tests/tls/gen_certs.sh` で作れる |
| `ORM_TEST_PG_WRONG_HOST` / `ORM_TEST_MYSQL_WRONG_HOST` | 同じサーバーに届くが、証明書にない名前 (CA を指定した場合は必須) |

## API リファレンス

公開 API はこの節に挙げるものである。`detail` namespace (`orm::detail`、`orm::migrate::detail`、`orm::introspect::detail`) は内部用で、変わりうる。例外は、断りがなければ `orm::Error` かその派生である。

### 値、driver、生SQL (`orm/core.hpp`、`orm/error.hpp`)

| API | 内容 |
| --- | --- |
| `Value` | `std::variant<std::monostate, int64_t, double, std::string, Blob, Scaled>`。`monostate` は NULL |
| `Blob`、`Scaled{value, scale}`、`to_string(Scaled)` | byte 列と、固定小数点数 (value / 10^scale) |
| `Rows{columns, rows, affected, last_id}` | 文の実行結果 |
| `Dialect` | `sqlite`、`postgres`、`mysql` |
| `Sql`、`UnsafeSql`、`unsafe_sql(std::string)` | 生SQL。`Sql` はコンパイル時の定数からだけ作れる |
| `Driver` | `exec(sql, params)`、`dialect()` が必須。任意は `ok()`、`tx_active()`、`tx_open()`、`set_statement_timeout(ms)`、`max_params()`、`upsert_row_alias()`、`set_statement_cache(n)`、`exec_each(sql, params, sink)` (行をためずに 1 行ずつ渡す) |
| `quote_ident(dialect, name)` | 識別子を引用符で囲む |
| `Error`、`UniqueViolation`、`ForeignKeyViolation`、`SerializationFailure`、`ConnectionError` | 例外 |

### driver (`drv/<db>/driver.hpp`)

| API | 内容 |
| --- | --- |
| `sqlite(path)`、`SqliteDriver` | `":memory:"` も指定できる |
| `postgres(conninfo)`、`PostgresDriver` | libpq の URI か key=value |
| `mysql(MysqlConfig)`、`MysqlDriver` | `MysqlConfig{host, user, password, database, port, unix_socket, ssl_ca}` |
| `to_dollar_placeholders(sql)` (`drv/postgres/placeholders.hpp`) | `?` を `$n` に変換する |

### 型 (`orm/types.hpp`、`orm/codec.hpp`)

| API | 内容 |
| --- | --- |
| `Decimal<P,S>` | `parse`、`from_raw`、`raw`、`str`、`+`、`-`、比較。`precision`、`scale` |
| `Uuid` | `parse`、`v7`、`str`、`bytes`、比較 |
| `Json{text}` | JSON の文字列 |
| `Type` | 列の型の列挙 |
| `Codec<T>` | 特殊化して `type`、`encode(const T&)`、`decode(const Value&)` を定義する |
| `to_value(v)`、`from_value<T>(value)` | `std::optional` を含めた変換 |
| `unwrap_optional<T>`、`type_of_field<T>()` | NULL 可の型の判定と、メンバの型に対応する `Type` |

### スキーマ (`orm/schema.hpp`)

| API | 内容 |
| --- | --- |
| `primary_key`、`auto_increment`、`unique`、`index` | メンバの annotation |
| `max_length(n)`、`default_sql(sql)`、`column(name)` | メンバの annotation |
| `references(^^T::m, on_delete)`、`references(^^T, "column", on_delete)` | 外部キー。`OnDelete` は `no_action`、`cascade`、`set_null`、`restrict_` |
| `renamed_from(name)` | メンバと struct の rename |
| `table(name)`、`composite_index("a,b")`、`composite_unique("a,b")` | struct の annotation |
| `table_of<T>()`、`schema_of<T...>()` | 実行時の `Table`、`Schema` |
| `Schema`、`Table`、`Column`、`IndexDef` | 実行時のスキーマ表現。`Table::find(name)` |
| `Attr`、`find_attr`、`members<T>()`、`table_name<T>`、`table_name_of`、`column_name_of` | reflection の補助 |

### 条件式と集計 (`orm/expr.hpp`)

| API | 内容 |
| --- | --- |
| `col<^^T::m>` (`Col<M>`) | `==`、`!=`、`<`、`<=`、`>`、`>=`、`in(vector)`、`is_null()`、`like(pattern)`、`contains`、`starts_with`、`ends_with`、`asc()`、`desc()`、`set(value)`、`as<^^Row::m>()` |
| `Expr<T...>` | 条件式。`&&`、`\|\|`、`!` で組み合わせる |
| `count()`、`count(col)`、`sum`、`avg`、`min`、`max` | 集計式 (`Agg`)。比較、`asc()`、`desc()`、`as<^^Row::m>()` |
| `Frag`、`Ident`、`Order`、`Assign`、`As` | 式の内部表現。通常は直接使わない |

### Db (`orm/db.hpp`)

| API | 内容 |
| --- | --- |
| `Db(std::unique_ptr<Driver>)`、`driver()`、`dialect()` | 接続を 1 つ所有する |
| `healthy()`、`in_transaction()` | 状態 |
| `on_query`、`QueryEvent{sql, elapsed, rows, failed}` | 文ごとの hook |
| `run(sql, params)`、`run(Frag)` | SQL をそのまま実行する (`sql` は実行時の文字列も受けるので、入力を連結しない) |
| `query(Sql, args...)`、`query(UnsafeSql, args...)`、`query_as<T>(Sql, args...)` | 生SQL。`query_as` は列名でメンバに割り当てる |
| `from<T>()` | `Query<T>` |
| `insert(row)`、`insert_many(rows)`、`save(row)`、`upsert(row, conflict)` | 書き込み。`save` は主キーが一致する行を上書きする |
| `on_conflict<^^T::m...>()` | `.update<^^T::m...>()` か `.do_nothing()` で `Conflict<T>` にする |
| `parents<Fk>(children)`、`children<Fk>(parents)` | relation の読み込み |
| `related<A, B>(sources)`、`connect<A, B>(a, b)`、`disconnect<A, B>(a, b)` | 多対多 |
| `create_with<Fk>(parent, children)` | nested write |
| `transaction(body)`、`transaction(TxOptions{isolation, retries}, body)` | `Isolation` は `default_`、`read_committed`、`repeatable_read`、`serializable` |
| `set_statement_timeout(ms)` | 1 文の実行時間の上限 |
| `set_statement_cache(n)` | 再利用する prepared statement の数 (既定 64、0 で無効) |

### Query (`orm/query.hpp`)

| API | 内容 |
| --- | --- |
| `where(expr)`、`having(expr)`、`group_by(col...)`、`order_by(order)` | 条件と並び。`order_by` と `where` は複数回呼べる |
| `inner_join<Fk>()`、`left_join<Fk>()` | join したテーブルを足した `Query` を返す |
| `limit(n)`、`offset(n)`、`distinct()`、`for_update()`、`all_rows()` | 指定 |
| `all()`、`first()`、`count()` | 読み込み |
| `select<Row>(items...)`、`select_column(expr)` | 射影と集計 |
| `update(col.set(v)...)`、`remove()` | 条件に合う行の更新と削除。戻り値は影響行数 |

### 接続プールと async (`orm/pool.hpp`、`orm/async.hpp`)

| API | 内容 |
| --- | --- |
| `Pool(factory, max)`、`acquire()`、`acquire(timeout)` | `Pool::Handle` を破棄すると返却する |
| `AsyncDb(pool, threads, acquire_timeout)`、`run(fn)` | `fn(Db&)` を worker で実行する `Task` |
| `Task<T>`、`sync_wait(task)` | `co_await` か `sync_wait` で実行する |
| `Executor(threads)`、`post(job)`、`on_worker()` | `AsyncDb` が使う worker |

### migration (`orm/migrate.hpp`、namespace `orm::migrate`)

| API | 内容 |
| --- | --- |
| `cli<Models...>(argc, argv, dialect, connect, options)` | CLI。第 5 引数は `CliOptions{dir, seed}` かディレクトリ |
| `generate(dir, name, schema, dialect, allow_destructive)` | migration を作る |
| `apply(db, dir)`、`rollback(db, dir, allow_data_loss)` | 適用と巻き戻し |
| `baseline(db, dir, allow_drift)`、`drift(db, dir)` | 既存 DB の取り込みと、`Drift{differences, warnings}` |
| `diff(old, now, dialect)`、`down_diff(old, now, dialect)` | `Plan{statements, destructive}` を作る |
| `serialize(schema)`、`parse(text)`、`snapshot_version` | snapshot の形式 |
| `DdlDialect`、`ddl_for(dialect)` (`orm/migrate/ddl.hpp`) | DB ごとの DDL |

### introspection (`orm/introspect/`、namespace `orm::introspect`)

| API | 内容 |
| --- | --- |
| `read(db)` | `Report{schema, warnings, lost, has_history}` |
| `header(schema, dialect, warnings)` | `pull` が書き出すヘッダ |
| `compare(expected, actual, dialect)` | 違いの一覧 |
| `read_sqlite`、`read_postgres`、`read_mysql` (`drv/<db>/introspect.hpp`) | `read` が選んで呼ぶ |

## 互換性の方針

- 版は SemVer の形式である。1.0.0 までは minor の更新でソースの互換性がなくなる変更を入れうる。patch の更新は互換性を保つ。`find_package(orm 0.1)` は同じ minor だけを受け付ける。
- 静的ライブラリであり、ABI の互換性は保証しない。更新したら利用側も作り直し、ライブラリと利用側は同じ版の GCC でビルドする。
- 公開 API は「API リファレンス」に挙げるものである。生成する SQL の文字列と例外の文面は、互換性の対象にしない。
- `migrations/` は新しい版でも使えるようにする。snapshot には版番号があり、新しい版は古い版を読む。古い版は新しい版の snapshot を拒否する。適用済みの `up.sql` は書き換えない (checksum で拒否する)。
- 対応するのは GCC 16.2 以降と CMake 3.30 以降である。テストする DB は PostgreSQL 18、MySQL 8.4、MariaDB 11.8 (MySQL 8.4 は Linux の CI job を削除する前の確認) と、SQLite 3.38 以降である。

## 検証結果と未対応の機能

2027-01-01 に macOS (arm64)、GCC 16.2 で、SQLite・PostgreSQL 18・MariaDB 13.1 のテストがすべて通った (CTest 22 件、うち doctest 125 ケース。ASan + UBSan でも成功)。phase 7 までの変更は、CI (Ubuntu 26.10 の MariaDB・MySQL 8.4・ASan / UBSan・ThreadSanitizer と macOS) でも通った。その後 Linux の job は削除し、現在の CI は clang-format と macOS のテストだけである (本物の MySQL、ThreadSanitizer、LeakSanitizer は CI で確認していない)。

| 検証したこと | 結果 |
| --- | --- |
| CRUD、条件式、relation、入れ子 transaction、接続プール | 3 DB で成功 |
| migration: 作成、列 rename、型変更、table rename、FK の付け外し、index 変更、テーブル削除 | 3 DB で成功 |
| transaction 内の `apply()` | 例外になり子行が残る (SQLite) |
| `find_package` のビルド | 成功 |
| SQLite と MariaDB Connector/C の FetchContent | 成功 (テストは SQLite と MariaDB) |
| 全型の往復と NULL、chrono のうるう日・マイクロ秒・1970 年以前 | 3 DB で成功 |
| `Decimal` の 18 桁の比較と合計 | 3 DB で一致 |
| migration: enum の列挙子の追加と削除、文字列から enum / UUID への型変更、列名指定、複合 index の追加・rename・削除 | 3 DB で成功 |
| 別テーブルの列、型違いの値、実行時文字列の生SQL、複合 index の未知の列名 | コンパイルエラーになる (CTest) |
| エラー分類、`on_query`、bind 上限を超える `insert_many`、upsert、join、集計 | 3 DB で成功 |
| retry、statement timeout、プール取得の timeout | 3 DB で成功 |
| 多対多の重複・存在しない参照・自テーブル同士、`create_with` の rollback と FK の上書き | 3 DB で成功 (macOS) |
| 2 接続の deadlock と再試行 | PostgreSQL と MariaDB で成功 |
| 未 join の列、`select` の割り当て漏れと型違い、無関係な FK の join | コンパイルエラーになる (CTest) |
| `unique` 列を参照する FK (自テーブルを含む) の作成と参照先の rename、失敗した文のある transaction、浮動小数の往復 | 3 DB で成功 (macOS) |
| 信頼できない CA を指定した接続 | PostgreSQL と MariaDB で失敗する |
| 正しい CA での接続と、ホスト名が違う場合の拒否 | PostgreSQL と MariaDB で確認 (macOS) |
| async の例外伝播、破棄時の未完了 job、pool の枯渇、worker からの破棄 | 3 DB と ASan + UBSan で成功 (macOS)。ThreadSanitizer (Linux) は job の削除前に成功 |
| テスト戦略の T-1〜T-25 | 3 DB で成功 (macOS)。状態は「テスト戦略」の表を参照 |
| `pull` (出力をコンパイルして実行)、`baseline`、`drift`、`seed` の失敗経路 | 3 DB で成功 (macOS。MySQL は MariaDB) |
| `rollback`、主キーの変更、循環 FK、MySQL の insert の読み直し | 3 DB で成功 (macOS。MySQL は MariaDB) |
| DDL の分割 (4-1) | 乱数で作った 20000 組の差分の SQL が、分割前と一致 |
| 乱数で作った 400 組のスキーマ (空のテーブル) の up → down → up | 適用できた組は、3 DB で catalog が一致 |
| ASan + UBSan (macOS。LeakSanitizer は含まない) | 成功 |
| libmysqlclient 26.10 (サーバーは MariaDB) | 成功 |
| 本物の MySQL 8.4 サーバー (Linux の CI job の削除前) | 成功 |
| Ubuntu 26.10 の CI (MariaDB、MySQL 8.4、ASan / UBSan、ThreadSanitizer) | 削除前は成功。現在は実行していない |
| macOS の CI | 成功 |
| install したパッケージを別のプロジェクトから利用 (driver の有無の組合せ、`ORM_FETCH_SQLITE`、CMake 3.30) | CI (macOS) は全 driver の組合せのみ成功。driver を絞った組合せは手元で確認 |
| fuzz (T-27): ASan + UBSan で固定 seed の 20000 回と、別の 4 つの seed で各 30 万回 | 成功 (macOS) |
| Windows | 未検証・対象外 |
| 高負荷・長時間運用 | 未検証 |

### 本番投入の前に

- `migrate::apply()` は transaction 内では例外になる。
- 値が変わる数値の変換 (`col<^^User::id> == 1.5`、`int64_t` の値と `int` の列の比較や `set`) はコンパイルエラーになる。
- NULL は昇順で先頭、降順で末尾に並ぶ (PostgreSQL では `NULLS FIRST` / `NULLS LAST` を付けて揃える)。生SQL の並びは DB の既定のままになる。
- 文字列の `==`、unique 制約、`like` の大文字小文字の扱いは DB で異なる。MySQL / MariaDB の既定の照合順序は `==` と unique でも区別しない。
- PostgreSQL は文が失敗した transaction を続けられない。例外を握りつぶして進んでも `transaction()` は最後に例外を投げる。失敗を許す場合は内側の `transaction()` で囲む。
- MySQL / MariaDB は deadlock で transaction 全体を rollback する。transaction 内で例外を握りつぶさない。
- 対象が MySQL なら、本物の MySQL サーバーでテストを通す。
- DB を手で変更したずれ (drift) は `drift` で確認する。比べない項目は「既存 DB の取り込みと drift」を参照。
- MySQL の DDL は rollback できない。migration は適用前に複製の DB で試し、バックアップを取る。
- GCC 16 の reflection は新しい機能なので、コンパイラの版を固定する。

### 対象外

次は対象にしない。

- GUI (Studio)
- Windows (未検証)
- self join、サブクエリ、UNION、window 関数 (生SQL で書く)
- 複合 FK、19 桁以上の Decimal
- read replica への振り分け、async の cancel、DB の非同期プロトコル

## テスト戦略

既存 OSS は本物の DB matrix、生成結果の snapshot、「2 回目の差分が空」の確認、脆弱性ごとの回帰テストを組み合わせている。本ライブラリは下の T-1〜T-28 を doctest と CTest だけで実装する。調査は 2026-12-31 に各リポジトリの既定ブランチで行った。見つからなかった手法は、存在しないとは断定しない。

### OSS ごとのテスト手法

| OSS | テストの層と DB matrix | migration・introspection の検証 | セキュリティ・回帰 |
| --- | --- | --- | --- |
| Prisma engines | `expect!` の snapshot を多用。[schema engine の CI](https://github.com/prisma/prisma-engines/blob/main/.github/workflows/test-schema-engine.yml) は SQLite、PostgreSQL、MySQL、MSSQL など | [再実行で差分なし、失敗 migration、drift](https://github.com/prisma/prisma-engines/blob/main/schema-engine/sql-migration-tests/tests/migrations/dev_diagnostic_tests.rs)、[既存データがある場合の警告](https://github.com/prisma/prisma-engines/blob/main/schema-engine/sql-migration-tests/tests/existing_data/mod.rs)、[introspection と再 introspection](https://github.com/prisma/prisma-engines/tree/main/schema-engine/sql-introspection-tests) | [advisory lock の並行テスト](https://github.com/prisma/prisma-engines/blob/main/schema-engine/sql-migration-tests/tests/migrations/advisory_locking.rs)。テストに issue 番号を残す |
| Prisma ORM 8 | [unit / integration / e2e / 型テスト](https://github.com/prisma/orm/blob/main/docs/Testing%20Guide.md)。[CI](https://github.com/prisma/orm/blob/main/.github/workflows/ci.yml) に PostgreSQL、MySQL 8.4、MariaDB 10.11、型の性能、coverage | [適用前の drift 検査を e2e で確認](https://github.com/prisma/orm/blob/main/test/integration/test/cli.migrate-drift-check.e2e.test.ts) | データ消失を防ぐ policy の e2e |
| SeaORM、SeaQuery、SeaSchema | [CI](https://github.com/SeaQL/sea-orm/blob/master/.github/workflows/rust.yml) で SQLite、PostgreSQL 14 / 16、MySQL lts / 5.7、MariaDB。[性能は SeaQuery の bench](https://github.com/SeaQL/sea-query/tree/master/benches) | [schema sync を実 DB で確認](https://github.com/SeaQL/sea-orm/blob/master/tests/schema_sync_tests.rs)、[migration のテスト](https://github.com/SeaQL/sea-orm/tree/master/sea-orm-migration/tests)、[作ったテーブルを discovery して比較](https://github.com/SeaQL/sea-schema/tree/master/tests/live) | [Debug 出力の接続パスワードを伏せる unit test](https://github.com/SeaQL/sea-orm/blob/master/src/database/mod.rs)。[issue ごとの再現 crate を CI で実行](https://github.com/SeaQL/sea-orm/tree/master/issues) |
| SQLAlchemy | SQL 文字列の assert と実 DB。[nox で DB を切り替える](https://github.com/sqlalchemy/sqlalchemy/blob/main/noxfile.py) (GitHub Actions は SQLite のみ)。[呼び出し回数とメモリの性能回帰](https://github.com/sqlalchemy/sqlalchemy/tree/main/test/aaa_profiling) | [reflection の共通テスト群](https://github.com/sqlalchemy/sqlalchemy/blob/main/lib/sqlalchemy/testing/suite/test_reflection.py) を各 dialect で実行 | [識別子の quote](https://github.com/sqlalchemy/sqlalchemy/blob/main/test/sql/test_quote.py)、[LIKE の autoescape](https://github.com/sqlalchemy/sqlalchemy/blob/main/test/sql/test_operators.py)、[ログの bind 値を隠す](https://github.com/sqlalchemy/sqlalchemy/blob/main/test/engine/test_logging.py)、[再接続](https://github.com/sqlalchemy/sqlalchemy/blob/main/test/engine/test_reconnect.py) |
| Alembic | SQLAlchemy の試験基盤を使い、sqlite、postgresql、mysql などを [nox の引数で選ぶ](https://github.com/sqlalchemy/alembic/blob/main/noxfile.py) | [autogenerate の差分を比較し、変更なしなら空になることを確認](https://github.com/sqlalchemy/alembic/tree/main/alembic/testing/suite)。[`check`](https://github.com/sqlalchemy/alembic/blob/main/alembic/command.py)[ コマンド](https://github.com/sqlalchemy/alembic/blob/main/alembic/command.py) で未反映の差分を失敗にする | 引用符を含む comment や default の出力テスト |
| sqlx | [PostgreSQL 13 / 17 と TLS 実装の matrix](https://github.com/transact-rs/sqlx/blob/main/.github/workflows/sqlx.yml)。[trybuild の compile-fail](https://github.com/transact-rs/sqlx/tree/main/tests/ui) | [可逆 migration、transaction なし、失敗時の lock 解放](https://github.com/transact-rs/sqlx/blob/main/tests/postgres/migrate.rs) | [4 GiB の長さ overflow を再現する回帰テスト](https://github.com/transact-rs/sqlx/blob/main/tests/postgres/rustsec.rs)。CI は `verify-ca` / `verify-full` でも接続 |
| GORM | [実 DB matrix](https://github.com/go-gorm/gorm/blob/master/.github/workflows/tests.yml) (SQLite、MySQL、MariaDB、PostgreSQL、SQL Server、TiDB、GaussDB)。[`go test -race`](https://github.com/go-gorm/gorm/blob/master/tests/tests_all.sh) | [AutoMigrate の型・index・予約語・特殊な名前](https://github.com/go-gorm/gorm/blob/master/tests/migrate_test.go) | 並行テスト (prepared statement、many2many) |
| ent | [unit は ](https://github.com/ent/ent/blob/master/.github/workflows/ci.yml)[`-race`](https://github.com/ent/ent/blob/master/.github/workflows/ci.yml)[、統合は MySQL / MariaDB / PostgreSQL の複数版](https://github.com/ent/ent/blob/master/.github/workflows/ci.yml)。生成コードが commit と一致することも確認 | [v1→v2 の適用後、2 回目は何も作らず、rename した列の値が残る](https://github.com/ent/ent/blob/master/entc/integration/migrate/migrate_test.go)。CI は master で作った DB に HEAD を適用 | [LIKE の escape を SQL と bind 値で固定](https://github.com/ent/ent/blob/master/dialect/sql/builder_test.go) |
| sqlpp23 | [SQL 出力の一致](https://github.com/rbock/sqlpp23/tree/main/tests/core/serialize)、[`PASS_REGULAR_EXPRESSION`](https://github.com/rbock/sqlpp23/tree/main/tests/core/asserts)[ による compile-fail](https://github.com/rbock/sqlpp23/tree/main/tests/core/asserts)、[接続プールの多 thread テスト](https://github.com/rbock/sqlpp23/blob/main/tests/include/sqlpp23/tests/core/connection_pool_tests.h)。CI 設定はリポジトリに見つからず未確認 | migration 機能なし | compile-fail で誤用を防ぐ |

fuzz と property test は、調査した範囲では専用の仕組みを確認できなかった。

### 脆弱性から学ぶ回帰テスト

| 事例 | 原因 | 本ライブラリで確認すること |
| --- | --- | --- |
| [SQLAlchemy GHSA-r8f3-r58r-x62g](https://github.com/sqlalchemy/sqlalchemy/security/advisories/GHSA-r8f3-r58r-x62g) (2026-12) | 内部 placeholder の置換が、quote 済みの識別子の中も書き換えた | `?` や引用符を含む識別子が `$n` 変換で変わらない (T-1、T-5) |
| [SQLx GHSA-xmrp-424f-vfpx](https://github.com/advisories/GHSA-xmrp-424f-vfpx) | 4 GiB 超の値で protocol の長さが切り詰められた | 長さの `int` への cast を検査する (T-10) |
| [SQLAlchemy CVE-2019-7164](https://github.com/advisories/GHSA-887w-45rq-vxgf)、[CVE-2019-7548](https://github.com/advisories/GHSA-38fc-9xqv-7f7q) | `order_by` / `group_by` に渡した文字列から SQL injection | 文字列を受ける API がないことを compile-fail で固定 (T-9) |
| [Drizzle CVE-2026-39356](https://github.com/drizzle-team/drizzle-orm/security/advisories/GHSA-gpj5-g38j-94v9) | 識別子の escape 漏れ | 3 DB で敵対的な識別子を往復する (T-1) |

### 実装するテスト

状態は「済」(現行テストで確認)、「一部」、「未」の 3 つ。3 DB は SQLite、PostgreSQL、MySQL / MariaDB。

| ID | 内容 | 観点 | 対象 DB | phase | 状態 |
| --- | --- | --- | --- | --- | --- |
| T-1 | 引用符、backtick、`?`、空白、予約語、非 ASCII を含むテーブル名と列名で migration と CRUD が通る。NUL は例外 | 識別子の quote | 3 DB | 2 | 済 |
| T-2 | injection 文字列を insert、where、`IN`、update、upsert、生SQL の bind で往復し、値が一致してテーブルが残る | SQL injection | 3 DB | 2 | 済 |
| T-3 | `contains` / `starts_with` / `ends_with` に `%` `_` `!` `\\` を含む値を渡し、字面どおりの行だけが返る | LIKE の wildcard | 3 DB | 2 | 済 |
| T-4 | TEXT の NUL と不正 UTF-8 は、DB ごとに例外か完全な往復かを固定し、黙って切り詰めない。Blob は全 256 値が往復する | 不正入力 | 3 DB | 2 | 済 |
| T-5 | `?`→`$n` 変換の表テスト: 引用符の中、入れ子の block comment、数字を含む dollar quote、`E''`、未終端 | unit / 回帰 | PostgreSQL (接続不要) | 2 | 済 |
| T-6 | 生SQL の複文は例外になり、2 文目は実行されない | stacked query | 3 DB | 2 | 済 |
| T-7 | 例外文と `on_query` に bind 値と接続パスワードが含まれない。MySQL の重複キーエラーは値を含むため、除去するか仕様として固定する | 秘密の漏れ | 3 DB | 2 | 済 |
| T-8 | TLS: 誤った CA の拒否 (済) に加え、ホスト名不一致の拒否と、正しい CA での成功 | TLS | PostgreSQL、MySQL / MariaDB | 2 | 済 |
| T-9 | compile-fail: join、射影の型違いと未 join、文字列の列名を `order_by` / `group_by` に渡せないこと | compile-fail | 接続不要 | 2 | 済 |
| T-10 | `INT_MAX` を超える長さは例外にする (PostgreSQL の値の長さ、SQLite の SQL 長)。長さ検査を関数に分けて、巨大な確保なしで試す | overflow | SQLite、PostgreSQL | 2 | 済 |
| T-11 | 代表的なクエリ (join、集計、upsert、paging) の生成 SQL を `on_query` で取り、方言ごとの期待文字列と比較する | snapshot | 3 DB | 2 | 済 |
| T-12 | 同じ fixture とクエリが 3 DB で同じ結果になる: NULL の並び、大文字小文字、空集合の集計、`limit` / `offset` | 方言差 | 3 DB | 2 | 一部 |
| T-13 | 並行: 直列化失敗と deadlock の retry、行 lock、同時 upsert、`Pool` を多 thread で枯渇させる | 並行 | 3 DB | 2 | 済 |
| T-14 | 接続をサーバー側で切ると `ConnectionError` になり、`Pool` は壊れた接続を再利用しない | 失敗復旧 | PostgreSQL、MySQL / MariaDB | 2 | 済 |
| T-15 | relation: SQL の回数が行数に比例しない。子の失敗で親も rollback される | 統合 / 性能 | 3 DB | 3 | 済 |
| T-16 | 全型・制約・index を持つモデルを apply した後、`generate` が何も作らず、2 回目の `apply` も空 | 差分の冪等性 | 3 DB | 4 | 済 |
| T-17 | up → down → up でスキーマが一致し、rename した列と残る列のデータが保たれる | 往復 | 3 DB | 4 | 済 |
| T-18 | 行がある状態で型変更、NOT NULL 化、主キー変更、テーブル作り直しを行う。適用できない変更は失敗し、元の行が残る | データ保持 | 3 DB | 4 | 済 |
| T-19 | 途中で失敗する `up.sql`: SQLite と PostgreSQL は全部戻る。MySQL は失敗を記録して以降を止める。lock は解放される | 失敗復旧 | 3 DB | 4 | 済 |
| T-20 | 2 接続が同時に `apply` しても、各 migration は 1 回だけ実行される | 並行 | 3 DB | 4 | 済 |
| T-21 | 旧版で作った `migrations/` を fixture として commit し、現行版で `apply` と `generate` ができる | 互換性 | 3 DB | 4 | 済 |
| T-22 | DML 権限だけのユーザーで CRUD は成功し、`apply` は失敗して何も残らない | 最小権限 | PostgreSQL、MySQL / MariaDB | 4 | 済 |
| T-23 | apply → introspect で差分ゼロ。`pull` した struct がコンパイルでき、再び差分ゼロ | introspection 往復 | 3 DB | 5 | 済 |
| T-24 | 手で列の追加、型変更、index 削除をすると `drift` が全部報告する。変更なしなら空 | drift | 3 DB | 5 | 済 |
| T-25 | 引用符、改行、comment 記号、C++ の予約語を含む DB の名前から `pull` しても、コードが注入されない | code injection | 3 DB | 5 | 済 |
| T-26 | async の例外伝播、終了時の未完了 job、pool 枯渇を ThreadSanitizer で実行する (Linux。macOS の GCC 16 では link に失敗) | data race | 3 DB | 6 | 済 (TSan は Linux の CI job の削除後は実行していない) |
| T-27 | 固定 seed の乱数と変異入力を `to_dollar_placeholders`、snapshot の parse (差分と `pull` の出力まで)、`Uuid` / `Decimal` / 日時の parse、introspection の SQL の分解に与え、ASan / UBSan で落ちないことを確認する | fuzz | 接続不要 | 7 | 済 |
| T-28 | `insert_many` や relation の発行 SQL 数を上限で固定する。実行時間は CI の合否にしない | 性能回帰 | SQLite | 7 | 済 |

ASan / UBSan は手元の macOS で実行する (CI の job はない)。GCC 16 は `-fsanitize=fuzzer` (libFuzzer) を受け付けないことを、GCC 16 の手元の環境で確認した。`-fsanitize-coverage=trace-pc` は使えるが、駆動部を自作する必要があるため、T-27 は coverage を使わない単純な変異にした (`tests/fuzz/`)。見つけた不具合は、壊れた snapshot を読んだ差分の計算の範囲外の読み取りと、数値の列の `.0` の DEFAULT が空になることで、どちらも直した。

## 実装 phase

GUI を除く全機能を phase 0 から 7 の順に実装した。phase 0〜7 は CI で確認した。Windows は未検証・対象外である。

| phase | 内容 | 追加される API | 主な内部実装 | 前提 | 完了条件 |
| --- | --- | --- | --- | --- | --- |
| 0 (済) | 不具合修正と検証基盤 | なし | `src/orm/` と src/drv/ への移動、 `.cpp` 分割、`apply()` の transaction 検査、snapshot の版番号 | なし | CI が macOS と Linux で通り、本物の MySQL でも通る (Linux の job は削除前) |
| 1 (済) | 型、複合 index、列名指定 | `Decimal`、`Uuid`、`Json`、`composite_index`、`composite_unique`、`column` | `Codec<T>`、DDL の型対応 | 0 | 全型が 3 DB で往復し、migration できる |
| 2 (済) | クエリ拡張、エラー、ログ | `upsert`、`*_join`、`select`、`on_query`、`for_update`、transaction の設定 | `Expr<T...>`、`Agg`、エラーコード変換 | 1 | 同じコードが 3 DB で同じ結果になる |
| 3 (済) | 多対多と nested write | `related`、`connect`、`disconnect`、`create_with` | 中間テーブルと `IN` | 2 | 失敗時に親子がまとめて rollback される |
| 4 (済) | migration 強化 | `rollback` | `down.sql`、主キー変更、循環 FK、DDL class 分割 | 1 | up → down → up でスキーマが一致する |
| 5 (済) | introspection、drift、seed | `pull`、`baseline`、`drift`、`seed` | catalog の読み取り、C++ の出力 | 4 | pull した struct との差分がゼロになる |
| 6 (済) | async | `AsyncDb`、`Task`、`sync_wait` | worker thread と coroutine | 2 | 並行テストが ThreadSanitizer で通る (Linux) |
| 7 (済) | リリース準備 | `find_package(orm)` | CMake の install / export、fuzz | 0〜6 | 別プロジェクトから利用できる。Windows は未検証・対象外 |

### phase ごとの作業

1 つの ID を 1 つの作業の単位にした。各 pull request は CI (clang-format、macOS のテスト) を通し、機能表の状態を更新する。テストは doctest (FetchContent、v2.5.3) で書く。

#### phase 0: 不具合修正と検証基盤

| ID | 作業 | 主な変更 | テスト・完了条件 |
| --- | --- | --- | --- |
| 0-1 (済) | doctest に移行 | `tests/test_{core,crud,migrate}.cpp` | 3 DB で 12 ケースが通る |
| 0-2 (済) | CI と clang-format | `.github/workflows/ci.yml` | format と test の 2 job |
| 0-3 (済) | transaction 内の `apply()` を例外にする | `Db::in_transaction()`、`migrate/runner.cpp` | 呼んでも子行が残り、例外になる |
| 0-4 (済) | snapshot に版番号 | `serialize` / `parse` | 版番号のない旧 snapshot を読める |
| 0-5 (済) | `src/orm/` と `src/drv/` へ移動、`.cpp` 分割 | CMake を `orm`、`orm_sqlite` などの target にする | 既存テストがそのまま通る |
| 0-6 (済) | compile fail テスト | `tests/compile_fail/` | 別テーブルの列、型違い、実行時文字列 (`std::string` と `const char*`) の 4 件 |
| 0-7 (済) | CI の拡張 | macOS、本物の MySQL、ASan / UBSan | 全 job が通る (Linux の job はその後削除) |
| 0-8 (済) | TLS の拒否テスト | `tests/test_tls.cpp`、driver の接続設定 | 不正な証明書で接続に失敗する |

#### phase 1: 型と制約

| ID | 作業 | 主な変更 | テスト・完了条件 |
| --- | --- | --- | --- |
| 1-1 (済) | `Codec<T>` に変換を集約 | `codec.hpp` | 振る舞いを変えず既存テストが通る |
| 1-2 (済) | chrono の 4 型 | `codec.hpp`、`codec.cpp`、PostgreSQL と MySQL の session 設定 | うるう日、マイクロ秒、1970 年以前が往復する |
| 1-3 (済) | `enum class` と CHECK | `schema.hpp`、DDL | 未知の値は例外。列挙子の追加が migration できる |
| 1-4 (済) | `Decimal<P,S>` | `types.hpp` | 桁あふれは例外。大小比較と合計が 3 DB で一致 |
| 1-5 (済) | `Uuid`、`Json` | `types.hpp` | 不正な文字列は例外。NULL を含めて往復する |
| 1-6 (済) | 列名指定と複合 index / unique | annotation、`IndexDef`、snapshot | 追加、削除、rename が migration できる |

#### phase 2: クエリと運用

| ID | 作業 | 主な変更 | テスト・完了条件 |
| --- | --- | --- | --- |
| 2-1 (済) | エラー分類 | `error.hpp`、各 driver | 一意制約と FK 違反が各型で届く |
| 2-2 (済) | `on_query` | `Db::run` | bind 値が event に含まれない |
| 2-3 (済) | 複数行 insert | `insert_many` | bind 上限を超える件数が 1 transaction で入る |
| 2-4 (済) | upsert | `Conflict<T>` | 更新と do nothing の両方 |
| 2-5 (済) | 複数テーブルの `Expr` と join | `expr.hpp`、`query.hpp` | 未 join の列はコンパイルエラー |
| 2-6 (済) | 射影、集計、group by、having、distinct | `Query`、`Agg` | 空の group の合計は `optional` |
| 2-7 (済) | isolation、retry、timeout、`for_update`、取得 timeout | `TxOptions`、`Pool` | 直列化失敗が再試行される |

#### phase 3: relation

| ID | 作業 | 主な変更 | テスト・完了条件 |
| --- | --- | --- | --- |
| 3-1 (済) | `related` | `Db` | SQL の発行回数が行数に比例しない |
| 3-2 (済) | `connect` / `disconnect` | `Db` | 重複の connect は何もしない |
| 3-3 (済) | `create_with` | `Db` | 子の失敗で親も rollback される |

#### phase 4: migration 強化

| ID | 作業 | 主な変更 | テスト・完了条件 |
| --- | --- | --- | --- |
| 4-1 (済) | DDL を `DdlDialect` に分割 | `migrate/`、`drv/*/ddl` | 生成 SQL が分割前と同じ |
| 4-2 (済) | `down.sql` と `rollback` | `diff`、`runner`、`cli` | rename を含む up → down → up でデータが残る |
| 4-3 (済) | 主キー変更 | `diff`、`drv/*/ddl` | 3 DB で変更できる |
| 4-4 (済) | 循環 FK | `diff` の並び替え、`references(型, 列名)` | 相互参照の 2 テーブルを作れる |
| 4-5 (済) | MySQL の挿入後読み直し | `Db::insert` | DEFAULT 値が返る |

#### phase 5: introspection と seed

| ID | 作業 | 主な変更 | テスト・完了条件 |
| --- | --- | --- | --- |
| 5-1〜5-3 (済) | SQLite、PostgreSQL、MySQL の読み取り | `drv/*/introspect` | 作ったスキーマを読むと差分ゼロ |
| 5-4 (済) | `pull` | `introspect/codegen` | 出力がコンパイルできる。不正な名前は報告する |
| 5-5 (済) | `baseline` と `drift` | `cli` | 手で列を足すと drift が出る |
| 5-6 (済) | `seed` | `CliOptions` | 失敗時は何も残らない |

#### phase 6: async

| ID | 作業 | 主な変更 | テスト・完了条件 |
| --- | --- | --- | --- |
| 6-1 (済) | worker と job queue | `async.cpp` | 終了時に未完了 job を待つ |
| 6-2 (済) | `Task` と `sync_wait` | `async.hpp` | 例外が呼び出し側に届く |
| 6-3 (済) | 並行テスト | CI に TSan job (その後削除) | pool 枯渇時も data race がない |

#### phase 7: リリース準備

| ID | 作業 | 主な変更 | テスト・完了条件 |
| --- | --- | --- | --- |
| 7-1 (済) | install / export | `cmake/ormConfig.cmake.in` | 別プロジェクトから `find_package(orm)` |
| 7-2 (済) | fuzz と長時間試験 | `tests/fuzz/` | snapshot と `?` 変換がクラッシュしない。長時間は回数を増やして実行する (DB の長時間の負荷試験はしていない) |
| 7-3 (済) | API リファレンスと互換性の方針 | `README.md` | 公開 API が全部載る |
| 7-4 (対象外) | Windows | なし | 未検証・対象外 |

#### リスク

| リスク | 対処 |
| --- | --- |
| GCC 16 の reflection の不具合 | CI で版を固定し、回避策にコメントを残す |
| Linux は CI で確認していない | Linux の対応が必要になったら job を戻す |
| MySQL と MariaDB の差 | CI で両方をテストする |
| snapshot の互換性 | 版番号を持たせ、旧版の読み込みテストを残す |
| clang-format と reflection 構文 | 版を 23.1.8 に固定する。annotation は `[[ = x ]]` と整形される |

## クラス一覧

抽象 interface は `Driver` と DDL 生成の 2 つに絞る。状態の「済」は現行コードにあるものを示す。

| namespace | クラス / 型 | 役割 | 状態 | 使い方 | 内部実装 |
| --- | --- | --- | --- | --- | --- |
| `orm` | `Error` | 例外の基底 | 済 | `catch (const orm::Error&)` | `std::runtime_error` を継承 |
| `orm` | `UniqueViolation`, `ForeignKeyViolation`, `SerializationFailure`, `ConnectionError` | エラー分類 | 済 | 個別に `catch` | driver がエラーコードから選ぶ |
| `orm` | `Value`, `Blob`, `Scaled`, `Rows` | driver との受け渡し | 済 | `db.query(...)` の戻り値 | `std::variant` の 6 種類。`Scaled` は `Decimal` 用 |
| `orm` | `Dialect`, `OnDelete`, `Type` | 列挙 | 済 | `orm::OnDelete::cascade` | DDL 生成の分岐に使う |
| `orm` | `Sql`, `UnsafeSql` | 生SQL の入口 | 済 | 文字列リテラル、`unsafe_sql(s)` | `consteval` constructor |
| `orm` | `Driver` | DB 境界の interface | 済 | 独自 DB は継承する | `exec`、`dialect` が必須。`ok`、bind 上限、timeout などは任意 |
| `orm` | `SqliteDriver`, `PostgresDriver`, `MysqlDriver` | 各 DB の実装 | 済 | `orm::sqlite(path)` など | 各 C API の prepared statement |
| `orm` | `MysqlConfig` | MySQL の接続設定 | 済 | 指示付き初期化子 | `ssl_ca` があれば証明書を検証 |
| `orm` | `Attr` | annotation | 済 | `[[=orm::unique]]` | 1 つの型にまとめ、種類で区別 |
| `orm` | `Column`, `Table`, `Schema` | 実行時のスキーマ表現 | 済 | `orm::schema_of<User>()` | reflection の結果を保持 |
| `orm` | `IndexDef` | 複合 index / unique | 済 | `composite_unique("a,b")` | `Table` が一覧を持つ |
| `orm` | `unwrap_optional` | NULL 可の型の判定 | 済 | 直接は使わない | 部分特殊化 |
| `orm` | `Codec<T>` | C++ 型と `Value` の変換 | 済 | 独自型は特殊化する | `type`、`encode`、`decode` |
| `orm` | `Decimal<P,S>`, `Uuid`, `Json` | 標準にない型 | 済 | struct のメンバにする | int64、16 byte 配列、文字列 |
| `orm` | `Ident`, `Frag` | 方言非依存の SQL 断片 | 済 | 直接は使わない | 実行直前に quote して `?` を並べる |
| `orm` | `Expr<T...>`, `Col<M>`, `Order<T>`, `Assign<T>` | 型付き条件式 | 済 | `col<^^User::id> > 0` | 演算子の多重定義で `Frag` を作る |
| `orm` | `Query<T, J...>` | クエリ、join、射影 | 済 | `db.from<User>()` | 条件を貯めて終端操作で実行。`J...` は join したテーブル |
| `orm` | `Agg<R, T...>`, `As<...>` | 集計式と射影の 1 項目 | 済 | `orm::count(col).as<^^Row::n>()` | `Row` との対応をコンパイル時に検査 |
| `orm` | `Conflict<T>`, `OnConflict<T>` | upsert の指定 | 済 | `on_conflict<^^User::email>()` | 方言ごとの構文を作る |
| `orm` | `QueryEvent`, `TxOptions`, `Isolation` | ログと transaction 設定 | 済 | `db.on_query`、`db.transaction(opts, fn)` | `Db` で時間を測る |
| `orm` | `Db` | CRUD、relation、transaction | 済 | `orm::Db db(orm::sqlite(path));` | `Driver` を 1 つ所有 |
| `orm` | `Pool` (`Return`, `Handle`) | 接続プール | 済 | `pool.acquire()` | `unique_ptr` の deleter で返却 |
| `orm` | `Executor`, `AsyncDb`, `Task<R>` | async | 済 | `co_await adb.run(fn)` | job queue と coroutine の再開 |
| `orm::migrate` | `Plan` | 生成 SQL と破壊的変更の一覧 | 済 | `diff(old, now, dialect)`、`down_diff(...)` | up と down の両方向に使う |
| `orm::migrate` | `DdlDialect` と `SqliteDdl`, `PostgresDdl`, `MysqlDdl` | DDL 生成 | 済 | 直接は使わない | `ddl_for(dialect)` で選ぶ |
| `orm::migrate` | `apply`、`rollback`、`Session` | 適用と履歴 | 済 | `apply(db, dir)`、`rollback(db, dir)` | 履歴テーブルと advisory lock |
| `orm::migrate` | `CliOptions` | CLI の設定 | 済 | `{.dir = "migrations", .seed = fn}` | `cli<Models...>` の引数 |
| `orm::migrate::detail` | `Index`, `Fk` | 差分計算用 | 済 | 直接は使わない | 名前をキーに比較する |
| `orm::introspect` | `Report` | 読み取った結果 | 済 | `introspect::read(db)` の戻り値 | `Schema` と警告の一覧 |

introspection と seed の処理は状態を持たないので、クラスにせず関数にする。

## ファイル一覧

ライブラリのコードはすべて `src/` に置き、`.hpp` と `.cpp` を同じ階層に並べる。DB の client library に依存しない本体は `src/orm/`、DB ごとの実装 (driver、DDL 生成、introspection) は `src/drv/` に分ける。include path は `src/` (install 後は `include/orm-db/`) で、本体は `#include "orm/db.hpp"`、driver は `#include "drv/sqlite/driver.hpp"` になる。

template でない実装は `.cpp` に置き、template と reflection のコードは `.hpp` に残す。CMake でライブラリをビルドして link する形である。

`db.hpp` と `migrate.hpp` は分割し、元の名前はまとめ役にしている。

```text
.
├── CMakeLists.txt               # DB と機能のフラグ、install / export
├── README.md                    # 説明
├── .clang-format                # 整形ルール
├── LICENSE                      # ライセンス
├── .github/
│   └── workflows/
│       └── ci.yml               # CI
├── cmake/
│   └── ormConfig.cmake.in       # find_package(orm) の設定
├── src/
│   ├── orm/                     # 特定の DB に依存しない本体
│   │   ├── core.hpp             # 値、Driver、生SQL
│   │   ├── core.cpp             # 値と識別子の処理
│   │   ├── error.hpp            # エラー分類
│   │   ├── schema.hpp           # annotation と reflection
│   │   ├── codec.hpp            # 型変換、chrono、enum
│   │   ├── codec.cpp            # 日時の文字列変換
│   │   ├── types.hpp            # Decimal, Uuid, Json
│   │   ├── types.cpp
│   │   ├── expr.hpp             # 条件式、集計、SQL 断片
│   │   ├── query.hpp            # Query (join、射影)
│   │   ├── db.hpp               # Db と上記の include
│   │   ├── db.cpp               # Db の実装
│   │   ├── pool.hpp             # Pool
│   │   ├── pool.cpp             # Pool の実装
│   │   ├── async.hpp            # AsyncDb, Task, Executor
│   │   ├── async.cpp
│   │   ├── migrate.hpp          # 公開 API と include
│   │   ├── migrate/
│   │   │   ├── diff.hpp         # 差分計算
│   │   │   ├── diff.cpp
│   │   │   ├── ddl.hpp          # DdlDialect interface
│   │   │   ├── ddl.cpp          # 方言で共通の DDL
│   │   │   ├── snapshot.hpp     # 版番号付き snapshot
│   │   │   ├── snapshot.cpp
│   │   │   ├── runner.hpp       # generate、apply、lock
│   │   │   ├── runner.cpp
│   │   │   ├── cli.hpp          # CLI command
│   │   │   └── cli.cpp
│   │   └── introspect/
│   │       ├── catalog.hpp      # 読み取りの共通処理 (tokenizer、DEFAULT の解析)
│   │       ├── catalog.cpp
│   │       ├── codegen.hpp      # pull の出力と drift の比較
│   │       └── codegen.cpp
│   └── drv/                     # 特定の DB に依存する実装はすべてここ
│       ├── sqlite/
│       │   ├── driver.hpp       # SQLite driver
│       │   ├── driver.cpp
│       │   ├── ddl.hpp          # SqliteDdl
│       │   ├── ddl.cpp
│       │   ├── introspect.hpp   # 実 DB の読み取り
│       │   └── introspect.cpp
│       ├── postgres/
│       │   ├── driver.hpp       # PostgreSQL driver
│       │   ├── driver.cpp
│       │   ├── placeholders.hpp # ? を $n に変換
│       │   ├── placeholders.cpp
│       │   ├── ddl.hpp          # PostgresDdl
│       │   ├── ddl.cpp
│       │   ├── introspect.hpp   # 実 DB の読み取り
│       │   └── introspect.cpp
│       └── mysql/
│           ├── driver.hpp       # MySQL / MariaDB driver
│           ├── driver.cpp
│           ├── ddl.hpp          # MysqlDdl
│           ├── ddl.cpp
│           ├── introspect.hpp   # 実 DB の読み取り
│           └── introspect.cpp
├── tests/
│   ├── main.cpp                 # doctest の main
│   ├── test_core.cpp            # ? 変換と quote
│   ├── test_models.hpp          # テスト用モデル
│   ├── test_util.hpp            # DB 一覧と共通処理
│   ├── test_crud.cpp            # CRUD
│   ├── test_migrate.cpp         # migration
│   ├── test_tls.cpp             # 証明書の拒否
│   ├── tls/
│   │   └── wrong_ca.pem         # 拒否テスト用の無関係な CA
│   ├── test_types.cpp           # 型、複合 index とその migration
│   ├── test_query.cpp
│   ├── test_relation.cpp
│   ├── test_catalog.hpp         # migration のテストの共通処理
│   ├── test_rollback.cpp
│   ├── test_primary_key.cpp
│   ├── test_circular.cpp
│   ├── test_insert.cpp
│   ├── test_migration_safety.cpp
│   ├── fixtures/migrations/     # 以前の版が生成した migration
│   ├── test_introspect.cpp
│   ├── test_async.cpp
│   ├── compile_fail/
│   │   ├── models.hpp           # 共通のモデル
│   │   └── *.cpp                # コンパイルエラーの確認
│   ├── test_strategy.cpp        # テスト戦略の T-1〜T-14
│   ├── test_review.cpp          # レビューで見つけた不具合の回帰
│   ├── test_fixture_models.hpp  # fixtures の migration のモデル
│   ├── test_sql_count.cpp       # SQL の数
│   ├── consumer/                # install したパッケージを使う別プロジェクト
│   └── fuzz/
│       └── test_fuzz.cpp        # parser の fuzz
└── examples/
    └── blog.cpp                 # 使用例
```
