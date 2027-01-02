# 実装

内部構造と、詳しい挙動と制限。使い方は [使い方](usage.md) を参照。

## 全体構成

コード生成は使わず、C++26 の静的 reflection と annotation で struct を直接スキーマにする。本体は `src/orm/`、DB ごとの実装は `src/drv/` に置き、template でない実装は `.cpp` に分けている。GCC 16 の `-freflection` が必要。

層は上から順に、スキーマ (reflection)、クエリ (`Frag`)、`Db`、`Driver` の 4 つである。上の層は下の層だけを使う。DB ごとの違いは `Driver` と DDL 生成に閉じ込める。

## 機能ごとの内部実装

| 機能 | 内部実装 |
| --- | --- |
| SQLite / PostgreSQL / MySQL | `Driver` を実装した 3 class。CMake フラグで選ぶ |
| 型付き CRUD・filter・並び替え・paging | reflection で列を列挙し、`Frag` に SQL 断片と bind 値を積む |
| バッチ insert | SQLite は 1 行ずつ、他は最大 1000 行の複数行 `VALUES`。1 transaction |
| upsert | `ON CONFLICT` / `ON DUPLICATE KEY UPDATE` |
| join・集計・group by | `Expr` が参照テーブルの型を持ち、未 join はコンパイルエラー |
| relation の eager load | キーを集めて `IN` で 500 件ずつ読む |
| 多対多・nested write | 中間テーブルと相手を `IN` で読む。親の採番 id を子の FK に入れる |
| transaction と入れ子 | 深さを数え、入れ子は `SAVEPOINT`。isolation と retry を指定できる |
| 接続プール | mutex と condition\_variable。壊れた接続と、生SQL で transaction を開いたまま返された接続は捨てる。取得 timeout あり |
| async | worker thread と `Pool` の上の coroutine |
| 生SQL | `consteval` の `Sql` 型。実行時文字列は `unsafe_sql` |
| migration の生成と適用 | 直前の snapshot との差分から SQL を生成 |
| down migration | 生成時に `down.sql` も作る |
| 主キー変更・循環 FK | SQLite は作り直し、他は制約の付け替え |
| 既存 DB の introspection | 各 DB の catalog を `Schema` に変換 |
| seed | 利用者の関数を transaction 内で呼ぶ |
| 日時・Decimal・UUID・JSON・enum 型 | `Codec<T>` が `Value` と相互変換 |
| 複合 index / unique | `Table` に index 定義の一覧を持つ |
| クエリログ・エラー分類 | `Db` で計測し、driver が各 DB のエラーコードを変換 |

## 型の対応

| C++ の型 | 内部実装 |
| --- | --- |
| `bool`, 整数, `double`, `std::string`, `Blob` (済) | `Codec<T>` が変換する |
| `std::chrono::sys_time<microseconds>` | 接続時に session を UTC にする |
| `std::chrono::local_time<microseconds>` | 変換せずに保存する |
| `std::chrono::year_month_day` | 不正な日付は例外 |
| `std::chrono::microseconds` | 0 以上 24 時間未満。範囲外は例外 |
| `enum class` | reflection で名前と相互変換 |
| `orm::Decimal<P,S>` (P は 18 以下) | int64 の固定小数点。double を経由しない |
| `orm::Uuid` | 16 byte を保持し小文字の文字列で受け渡す |
| `orm::Json` | 文字列を保持し、検証は DB に任せる。SQLite は CHECK (`json_valid`) を付ける |

注意する点は次のとおり。

- SQLite の `Decimal` は生SQL では 10^S 倍の整数に見える。`default_sql` も 10^S 倍の値を書く。型や S を変える migration は SQLite では生成できない (値の意味が変わるため、例外になる)。
- SQLite の日時は `YYYY-MM-DD HH:MM:SS[.ffffff]` の TEXT で、端数が 0 なら小数部を省く。
- `DATETIME(6)` の列に `CURRENT_TIMESTAMP` の DEFAULT を付けるには、MySQL では `default_sql("CURRENT_TIMESTAMP(6)")` が必要である (MariaDB はなくてもよい)。SQLite はこの書き方を受け付けない。
- `Json` は PostgreSQL と MySQL が表記 (空白など) を整えるので、読み戻した文字列が一致するとは限らない。MySQL の `JSON` 列は `==` で文字列と比較できない場合がある。
- `Uuid::v7()` の乱数は `std::random_device` を使う。推測されたくない ID に使う場合は、環境の乱数源を確認する。
- `enum class` の列挙子の名前を変えると、古い名前の削除と新しい名前の追加になる。使っている行があると `apply` が失敗するので、先にデータを移す。
- MySQL は index の長さに上限 (3072 byte) があるので、複合 index の文字列の列には `max_length` を付ける。

## クエリと relation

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

## migration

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
- 以前の版で作った migration のうち `down.sql` がないので、戻せない。
- MySQL は主キーの変更などで途中まで適用して失敗すると、外した FK が戻らないまま残る。手で直すまで参照整合性は保たれないので、本番の前に同じデータの複製で試す。
- 削除した行の id は、採番の付け直し (主キー変更とその rollback) の後に再利用されうる。

## async

固定数の worker thread が `Pool` から接続を取り、渡された関数を実行して接続を返してから、coroutine を worker 上で再開する。transaction は 1 つの関数内で完結させ、thread をまたがない。同時実行数は thread 数が上限で、cancel は対応しない。

`AsyncDb` の破棄は、投入済みの job と、その再開後に積まれた job がすべて終わるまで待つ。worker 自身から破棄した場合は自分を join せず、残りの job をその場で実行する。ただし `run` に渡した関数の中で破棄すると、その関数の接続は返っていないので、残りの job は接続を待って timeout しうる。

最適化なし (`-O0`) では、DB を待たずに終わる `Task` を 1 つの coroutine で数万回以上 `co_await` すると stack があふれる (`-O2` では起きない)。

自作の coroutine などから使う場合に守ることは次のとおり。

- `Pool` は `AsyncDb` より長生きさせ、`Pool` の factory は複数の thread から呼べるようにする。
- `Task` は `co_await` か `sync_wait` に渡すまで実行しない。どちらも 1 回だけである。`fn` が参照で捕まえた変数は完了まで生かし、完了を待っている coroutine は破棄しない。
- `Db&` は `fn` の中だけで使う。`fn` から `Task` や `Query` を返すとコンパイルエラーになる。`Db&` を指すポインタも返さない。
- `co_await` の後の処理は worker で動く。長く止まる処理は、その間 worker を 1 本使う。
- 自作の coroutine から `co_await` する場合は、`initial_suspend` で止めてから再開する (`orm::Task` はそうする)。GCC 16 の生成コードは frame の参照数を atomic に扱わないので、`suspend_never` ですぐに始めると data race になる。
- `sync_wait` は worker で呼ぶと `orm::Error` になる。
- worker が接続の空きを待つ上限は 30 秒 (`AsyncDb` の第 3 引数) で、超えると `orm::Error` になる。`fn` の中で追加の接続を `pool.acquire()` すると、この上限が効かず止まりうる。
- 中断せずに終わる `Task` を 1 つの coroutine で大量に (100 万回など) 待つと、最適化なし (`-O0`) では stack を使い切る。

## prepared statement の再利用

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

## セキュリティの内部実装

| 脅威 | 内部実装 |
| --- | --- |
| 値の SQL injection | `Frag` が値を別の配列に持ち、SQL には `?` だけを置く |
| 識別子の injection | `quote_ident` が引用符を二重化する |
| 生SQL の文字列連結 | `Sql` の constructor が `consteval` |
| 複文の実行 (stacked query) | SQLite は残りの文を検査、PostgreSQL は `PQexecParams`、MySQL は multi-statement 無効 |
| ORM leak (filter を利用者が組み立てて秘密列を推測) | 列は `col<^^T::m>` のコンパイル時指定 |
| LIKE の wildcard 注入 | `ESCAPE '!'` を付ける |
| 全件 update / delete の事故 | 実行前に条件の有無を検査する |
| migration でのデータ消失 | 差分計算が破壊的な変更を別の一覧にする |
| migration の同時実行・改変 | SQLite は `BEGIN IMMEDIATE`、他は advisory lock |
| 既存 DB 由来の名前によるコード注入 | C++ の識別子として検査し、文字列は escape する。DEFAULT は定数だけを解析して書き直す |
| エラーやログからの漏洩 | PostgreSQL は行の値を含む DETAIL を返さない |

## ビルドの内部

| フラグ | 内部実装 |
| --- | --- |
| `ORM_WITH_SQLITE` | `find_package(SQLite3)` |
| `ORM_FETCH_SQLITE` | FetchContent (3.55.0、SHA256 固定) |
| `ORM_WITH_POSTGRES` | `find_package(PostgreSQL)`。libpq は CMake 非対応のため FetchContent なし |
| `ORM_WITH_MYSQL` | pkg-config で libmariadb か mysqlclient |
| `ORM_FETCH_MARIADB` | FetchContent (Connector/C v3.4.12) |

## テスト

fuzz テストは固定の seed で 1 parser あたり 20000 回実行する。長く、または別の入力で実行する場合は `ORM_FUZZ_ITERATIONS` と `ORM_FUZZ_SEED` を指定する。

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

### 実装しているテスト

状態は「済」(現行テストで確認)、「一部」、「未」の 3 つ。3 DB は SQLite、PostgreSQL、MySQL / MariaDB。

| ID | 内容 | 観点 | 対象 DB | 状態 |
| --- | --- | --- | --- | --- |
| T-1 | 引用符、backtick、`?`、空白、予約語、非 ASCII を含むテーブル名と列名で migration と CRUD が通る。NUL は例外 | 識別子の quote | 3 DB | 済 |
| T-2 | injection 文字列を insert、where、`IN`、update、upsert、生SQL の bind で往復し、値が一致してテーブルが残る | SQL injection | 3 DB | 済 |
| T-3 | `contains` / `starts_with` / `ends_with` に `%` `_` `!` `\\` を含む値を渡し、字面どおりの行だけが返る | LIKE の wildcard | 3 DB | 済 |
| T-4 | TEXT の NUL と不正 UTF-8 は、DB ごとに例外か完全な往復かを固定し、黙って切り詰めない。Blob は全 256 値が往復する | 不正入力 | 3 DB | 済 |
| T-5 | `?`→`$n` 変換の表テスト: 引用符の中、入れ子の block comment、数字を含む dollar quote、`E''`、未終端 | unit / 回帰 | PostgreSQL (接続不要) | 済 |
| T-6 | 生SQL の複文は例外になり、2 文目は実行されない | stacked query | 3 DB | 済 |
| T-7 | 例外文と `on_query` に bind 値と接続パスワードが含まれない。MySQL の重複キーエラーは値を含むため、除去するか仕様として固定する | 秘密の漏れ | 3 DB | 済 |
| T-8 | TLS: 誤った CA の拒否 (済) に加え、ホスト名不一致の拒否と、正しい CA での成功 | TLS | PostgreSQL、MySQL / MariaDB | 済 |
| T-9 | compile-fail: join、射影の型違いと未 join、文字列の列名を `order_by` / `group_by` に渡せないこと | compile-fail | 接続不要 | 済 |
| T-10 | `INT_MAX` を超える長さは例外にする (PostgreSQL の値の長さ、SQLite の SQL 長)。長さ検査を関数に分けて、巨大な確保なしで試す | overflow | SQLite、PostgreSQL | 済 |
| T-11 | 代表的なクエリ (join、集計、upsert、paging) の生成 SQL を `on_query` で取り、方言ごとの期待文字列と比較する | snapshot | 3 DB | 済 |
| T-12 | 同じ fixture とクエリが 3 DB で同じ結果になる: NULL の並び、大文字小文字、空集合の集計、`limit` / `offset` | 方言差 | 3 DB | 一部 |
| T-13 | 並行: 直列化失敗と deadlock の retry、行 lock、同時 upsert、`Pool` を多 thread で枯渇させる | 並行 | 3 DB | 済 |
| T-14 | 接続をサーバー側で切ると `ConnectionError` になり、`Pool` は壊れた接続を再利用しない | 失敗復旧 | PostgreSQL、MySQL / MariaDB | 済 |
| T-15 | relation: SQL の回数が行数に比例しない。子の失敗で親も rollback される | 統合 / 性能 | 3 DB | 済 |
| T-16 | 全型・制約・index を持つモデルを apply した後、`generate` が何も作らず、2 回目の `apply` も空 | 差分の冪等性 | 3 DB | 済 |
| T-17 | up → down → up でスキーマが一致し、rename した列と残る列のデータが保たれる | 往復 | 3 DB | 済 |
| T-18 | 行がある状態で型変更、NOT NULL 化、主キー変更、テーブル作り直しを行う。適用できない変更は失敗し、元の行が残る | データ保持 | 3 DB | 済 |
| T-19 | 途中で失敗する `up.sql`: SQLite と PostgreSQL は全部戻る。MySQL は失敗を記録して以降を止める。lock は解放される | 失敗復旧 | 3 DB | 済 |
| T-20 | 2 接続が同時に `apply` しても、各 migration は 1 回だけ実行される | 並行 | 3 DB | 済 |
| T-21 | 旧版で作った `migrations/` を fixture として commit し、現行版で `apply` と `generate` ができる | 互換性 | 3 DB | 済 |
| T-22 | DML 権限だけのユーザーで CRUD は成功し、`apply` は失敗して何も残らない | 最小権限 | PostgreSQL、MySQL / MariaDB | 済 |
| T-23 | apply → introspect で差分ゼロ。`pull` した struct がコンパイルでき、再び差分ゼロ | introspection 往復 | 3 DB | 済 |
| T-24 | 手で列の追加、型変更、index 削除をすると `drift` が全部報告する。変更なしなら空 | drift | 3 DB | 済 |
| T-25 | 引用符、改行、comment 記号、C++ の予約語を含む DB の名前から `pull` しても、コードが注入されない | code injection | 3 DB | 済 |
| T-26 | async の例外伝播、終了時の未完了 job、pool 枯渇を ThreadSanitizer で実行する (Linux。macOS の GCC 16 では link に失敗) | data race | 3 DB | 済 (TSan は現在の CI では実行していない) |
| T-27 | 固定 seed の乱数と変異入力を `to_dollar_placeholders`、snapshot の parse (差分と `pull` の出力まで)、`Uuid` / `Decimal` / 日時の parse、introspection の SQL の分解に与え、ASan / UBSan で落ちないことを確認する | fuzz | 接続不要 | 済 |
| T-28 | `insert_many` や relation の発行 SQL 数を上限で固定する。実行時間は CI の合否にしない | 性能回帰 | SQLite | 済 |

ASan / UBSan は手元の macOS で実行する (CI の job はない)。GCC 16 は `-fsanitize=fuzzer` (libFuzzer) を受け付けないことを、GCC 16 の手元の環境で確認した。`-fsanitize-coverage=trace-pc` は使えるが、駆動部を自作する必要があるため、T-27 は coverage を使わない単純な変異にした (`tests/fuzz/`)。見つけた不具合は、壊れた snapshot を読んだ差分の計算の範囲外の読み取りと、数値の列の `.0` の DEFAULT が空になることで、どちらも直した。

### 検証結果

2027-01-01 に macOS (arm64)、GCC 16.2 で、SQLite・PostgreSQL 18・MariaDB 13.1 のテストがすべて通った (CTest 22 件、うち doctest 125 ケース。ASan + UBSan でも成功)。それまでの変更は、CI (Ubuntu 26.10 の MariaDB・MySQL 8.4・ASan / UBSan・ThreadSanitizer と macOS) でも通った。その後 Linux の job は削除し、現在の CI は clang-format と macOS のテストだけである (本物の MySQL、ThreadSanitizer、LeakSanitizer は CI で確認していない)。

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
| 下の表の T-1〜T-25 | 3 DB で成功 (macOS)。状態は下の表を参照 |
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
