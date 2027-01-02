# 他のライブラリとの比較

2026-12-31 時点の調査。速さの比較は [ベンチマーク](benchmark.md) を参照。

## 既存 OSS の機能一覧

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

## 機能ごとの対応

○ は対応、△ は一部、× は未対応、— は未調査。他ツールの欄は一般的な知識を含む概略である。本ライブラリの欄の「済」は現行コードで動くものを示す。使い方は [README](usage.md) を参照。

| 機能 | Prisma | SeaORM | SQLAlchemy | 本ライブラリ |
| --- | --- | --- | --- | --- |
| SQLite / PostgreSQL / MySQL | ○ (8 は PostgreSQL が先行) | ○ | ○ | 済 |
| 型付き CRUD・filter・並び替え・paging | ○ | ○ | ○ | 済 |
| バッチ insert | ○ | ○ | ○ | 済 |
| upsert | ○ | ○ | ○ | 済 |
| join・集計・group by | ○ | ○ | ○ | 済 |
| relation の eager load | ○ | ○ | ○ | 済 |
| 多対多・nested write | ○ | ○ | ○ | 済 |
| transaction と入れ子 | ○ | ○ | ○ | 済 |
| 接続プール | ○ | ○ | ○ | 済 |
| async | ○ | ○ | ○ | 済 |
| 生SQL | ○ | ○ | ○ | 済 |
| migration の生成と適用 | ○ | ○ | ○ (Alembic) | 済 |
| down migration | △ | ○ | ○ | 済 |
| 主キー変更・循環 FK | — | — | — | 済 |
| 既存 DB の introspection | ○ | ○ | ○ | 済 |
| seed | ○ | △ | × | 済 |
| 日時・Decimal・UUID・JSON・enum 型 | ○ | ○ | ○ | 済 |
| 複合 index / unique | ○ | ○ | ○ | 済 |
| クエリログ・エラー分類 | ○ | ○ | ○ | 済 |
| GUI (Studio) | ○ | △ | × | 対象外 |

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

| 脅威 | 既存 OSS の状況 | 本ライブラリの対処 | 使い方 (API) |
| --- | --- | --- | --- |
| 値の SQL injection | 各 ORM とも bind が基本。[GORM は `Order`・`Raw`・`Table` などが escape しないと明記](https://gorm.io/docs/security.html) | 値は常に bind (済) | `col<^^User::name> == input` |
| 識別子の injection | [Drizzle は識別子の escape 漏れで CVE-2026-39356 (High)](https://github.com/drizzle-team/drizzle-orm/security/advisories/GHSA-gpj5-g38j-94v9)。0.45.2 で修正 | 列名は reflection 由来のみ (済) | 文字列で列名を渡す API はない |
| 生SQL の文字列連結 | Prisma は危険な API を `...Unsafe` と命名。sqlx は `bind` を使う | 定数だけを受ける (済) | `db.query("... ?", x)`、例外的に `orm::unsafe_sql(s)` |
| 複文の実行 (stacked query) | DB と driver の設定しだい | 1 呼び出し 1 文 (済) | 設定は不要 |
| ORM leak (filter を利用者が組み立てて秘密列を推測) | [Django で実例が解説されている](https://www.elttam.com/blog/plormbing-your-django-orm/)。[Prisma も同様](https://www.elttam.com/blog/plorming-your-primsa-orm)。対策は許可リスト | request をそのまま filter にする API がない (済。join でも同じ) | 条件は C++ のコードで組み立てる |
| LIKE の wildcard 注入 | 多くは利用者側で escape | `%` `_` を escape する (済) | `col<^^User::name>.contains(input)` |
| 全件 update / delete の事故 | Prisma は `updateMany` などを明示的に呼ぶ | `where` がなければ例外 (済) | 全件は `.all_rows().remove()` |
| migration でのデータ消失 | Prisma 8 は削除か rename かを確認 | 破壊的変更は許可制 (済) | `--allow-destructive`、`rollback --allow-data-loss` |
| migration の同時実行・改変 | 一般に履歴テーブル・checksum・lock で防ぐ | 同じ方式 (済) | `app apply` |
| 既存 DB 由来の名前によるコード注入 | — | 生成コードに不正な名前を書かない (済) | `app pull` の警告を確認する |
| エラーやログからの漏洩 | 利用者側の設定に依存 | `QueryEvent` に bind 値を含めない (済) | `db.on_query` |

## テスト手法

既存 OSS は本物の DB matrix、生成結果の snapshot、「2 回目の差分が空」の確認、脆弱性ごとの回帰テストを組み合わせている。本ライブラリのテストは [実装](implementation.md#テスト) を参照。調査は 2026-12-31 に各リポジトリの既定ブランチで行った。見つからなかった手法は、存在しないとは断定しない。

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
