# API リファレンス

公開 API はこの文書に挙げるものである。`detail` namespace (`orm::detail`、`orm::migrate::detail`、`orm::introspect::detail`) は内部用で、変わりうる。例外は、断りがなければ `orm::Error` かその派生である。

## 値、driver、生SQL (`orm/core.hpp`、`orm/error.hpp`)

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

## driver (`drv/<db>/driver.hpp`)

| API | 内容 |
| --- | --- |
| `sqlite(path)`、`SqliteDriver` | `":memory:"` も指定できる |
| `postgres(conninfo)`、`PostgresDriver` | libpq の URI か key=value |
| `mysql(MysqlConfig)`、`MysqlDriver` | `MysqlConfig{host, user, password, database, port, unix_socket, ssl_ca}` |
| `to_dollar_placeholders(sql)` (`drv/postgres/placeholders.hpp`) | `?` を `$n` に変換する |

## 型 (`orm/types.hpp`、`orm/codec.hpp`)

| API | 内容 |
| --- | --- |
| `Decimal<P,S>` | `parse`、`from_raw`、`raw`、`str`、`+`、`-`、比較。`precision`、`scale` |
| `Uuid` | `parse`、`v7`、`str`、`bytes`、比較 |
| `Json{text}` | JSON の文字列 |
| `Type` | 列の型の列挙 |
| `Codec<T>` | 特殊化して `type`、`encode(const T&)`、`decode(const Value&)` を定義する |
| `to_value(v)`、`from_value<T>(value)` | `std::optional` を含めた変換 |
| `unwrap_optional<T>`、`type_of_field<T>()` | NULL 可の型の判定と、メンバの型に対応する `Type` |

## スキーマ (`orm/schema.hpp`)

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

## 条件式と集計 (`orm/expr.hpp`)

| API | 内容 |
| --- | --- |
| `col<^^T::m>` (`Col<M>`) | `==`、`!=`、`<`、`<=`、`>`、`>=`、`in(vector)`、`is_null()`、`like(pattern)`、`contains`、`starts_with`、`ends_with`、`asc()`、`desc()`、`set(value)`、`as<^^Row::m>()` |
| `Expr<T...>` | 条件式。`&&`、`\|\|`、`!` で組み合わせる |
| `count()`、`count(col)`、`sum`、`avg`、`min`、`max` | 集計式 (`Agg`)。比較、`asc()`、`desc()`、`as<^^Row::m>()` |
| `Frag`、`Ident`、`Order`、`Assign`、`As` | 式の内部表現。通常は直接使わない |

## Db (`orm/db.hpp`)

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

## Query (`orm/query.hpp`)

| API | 内容 |
| --- | --- |
| `where(expr)`、`having(expr)`、`group_by(col...)`、`order_by(order)` | 条件と並び。`order_by` と `where` は複数回呼べる |
| `inner_join<Fk>()`、`left_join<Fk>()` | join したテーブルを足した `Query` を返す |
| `limit(n)`、`offset(n)`、`distinct()`、`for_update()`、`all_rows()` | 指定 |
| `all()`、`first()`、`count()` | 読み込み |
| `select<Row>(items...)`、`select_column(expr)` | 射影と集計 |
| `update(col.set(v)...)`、`remove()` | 条件に合う行の更新と削除。戻り値は影響行数 |

## 接続プールと async (`orm/pool.hpp`、`orm/async.hpp`)

| API | 内容 |
| --- | --- |
| `Pool(factory, max)`、`acquire()`、`acquire(timeout)` | `Pool::Handle` を破棄すると返却する |
| `AsyncDb(pool, threads, acquire_timeout)`、`run(fn)` | `fn(Db&)` を worker で実行する `Task` |
| `Task<T>`、`sync_wait(task)` | `co_await` か `sync_wait` で実行する |
| `Executor(threads)`、`post(job)`、`on_worker()` | `AsyncDb` が使う worker |

## migration (`orm/migrate.hpp`、namespace `orm::migrate`)

| API | 内容 |
| --- | --- |
| `cli<Models...>(argc, argv, dialect, connect, options)` | CLI。第 5 引数は `CliOptions{dir, seed}` かディレクトリ |
| `generate(dir, name, schema, dialect, allow_destructive)` | migration を作る |
| `apply(db, dir)`、`rollback(db, dir, allow_data_loss)` | 適用と巻き戻し |
| `baseline(db, dir, allow_drift)`、`drift(db, dir)` | 既存 DB の取り込みと、`Drift{differences, warnings}` |
| `diff(old, now, dialect)`、`down_diff(old, now, dialect)` | `Plan{statements, destructive}` を作る |
| `serialize(schema)`、`parse(text)`、`snapshot_version` | snapshot の形式 |
| `DdlDialect`、`ddl_for(dialect)` (`orm/migrate/ddl.hpp`) | DB ごとの DDL |

## introspection (`orm/introspect/`、namespace `orm::introspect`)

| API | 内容 |
| --- | --- |
| `read(db)` | `Report{schema, warnings, lost, has_history}` |
| `header(schema, dialect, warnings)` | `pull` が書き出すヘッダ |
| `compare(expected, actual, dialect)` | 違いの一覧 |
| `read_sqlite`、`read_postgres`、`read_mysql` (`drv/<db>/introspect.hpp`) | `read` が選んで呼ぶ |

## 互換性の方針

- 版は SemVer の形式である。1.0.0 までは minor の更新でソースの互換性がなくなる変更を入れうる。patch の更新は互換性を保つ。`find_package(orm 0.1)` は同じ minor だけを受け付ける。
- 静的ライブラリであり、ABI の互換性は保証しない。更新したら利用側も作り直し、ライブラリと利用側は同じ版の GCC でビルドする。
- 公開 API はこの文書に挙げるものである。生成する SQL の文字列と例外の文面は、互換性の対象にしない。
- `migrations/` は新しい版でも使えるようにする。snapshot には版番号があり、新しい版は古い版を読む。古い版は新しい版の snapshot を拒否する。適用済みの `up.sql` は書き換えない (checksum で拒否する)。
- 対応するのは GCC 16.2 以降と CMake 3.30 以降である。テストする DB は PostgreSQL 18、MySQL 8.4、MariaDB 11.8 (MySQL 8.4 は現在の CI では確認していない) と、SQLite 3.38 以降である。
