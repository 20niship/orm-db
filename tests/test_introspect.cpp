// テスト戦略の T-23〜T-25 と、baseline、seed。
// pull の出力は実際にコンパイルして実行し、struct から読んだスキーマを実 DB と比べる。
#include <fstream>

#include "orm/introspect/codegen.hpp"
#include "test_catalog.hpp"
#include "test_fixture_models.hpp"

using orm::introspect::compare;
using orm::introspect::header;
using Lines = std::vector<std::string>;

namespace {

const std::initializer_list<const char*> fixture_tables = {"ArticleLabel", "Article", "Label", "Account"};

// 他のテストが残したテーブルは drift に出るので、全部消す。
void drop_all(orm::Db& db) {
  const auto d = db.dialect();
  if(d == orm::Dialect::sqlite) db.run("PRAGMA foreign_keys = OFF");
  if(d == orm::Dialect::mysql) db.run("SET FOREIGN_KEY_CHECKS = 0");
  for(auto& t : orm::introspect::read(db).schema) db.run("DROP TABLE " + orm::quote_ident(d, t.name) + (d == orm::Dialect::postgres ? " CASCADE" : ""));
  db.run("DROP TABLE IF EXISTS _orm_migrations");
  if(d == orm::Dialect::sqlite) db.run("PRAGMA foreign_keys = ON");
  if(d == orm::Dialect::mysql) db.run("SET FOREIGN_KEY_CHECKS = 1");
}

orm::Schema fixture_schema() {
  return orm::schema_of<fx::Account, fx::Article, fx::Label, fx::ArticleLabel>();
}

std::string slurp(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

// pull の出力をコンパイルし、実行して schema() を受け取る。
orm::Schema compiled_schema(const std::string& models) {
  const auto dir = test::temp("probe");
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "models.hpp", std::ios::binary) << models;
  std::ofstream(dir / "main.cpp") << "#include <fstream>\n#include \"models.hpp\"\n#include \"orm/migrate/snapshot.hpp\"\n"
                                     "int main(int, char** argv) { std::ofstream(argv[1], std::ios::binary) << orm::migrate::serialize(pulled::schema()); }\n";
  const std::string d = dir.string();
  std::string command = std::string("\"" ORM_TEST_CXX "\" " ORM_TEST_CXX_FLAGS " -std=c++26 -freflection -Wall -I \"" ORM_TEST_INCLUDE "\" -o \"") + d + "/probe\" \"" + d +
                        "/main.cpp\" \"" ORM_TEST_CORE_LIB "\" && \"" + d + "/probe\" \"" + d + "/schema\"";
#ifdef _WIN32
  command = "\"" + command + "\""; // cmd.exe は、引用符で始まる行の最初と最後の引用符を取り除く。
#endif
  REQUIRE_MESSAGE(std::system(command.c_str()) == 0, models);
  return orm::migrate::parse(slurp(dir / "schema"));
}

const orm::Table& table_of(const orm::Schema& s, const std::string& name) {
  for(auto& t : s)
    if(t.name == name) return t;
  FAIL("no table " << name);
  return s.front();
}

bool mentions(const Lines& lines, const std::string& text) {
  return std::ranges::any_of(lines, [&](auto& l) { return l.contains(text); });
}

int cli(const orm::Pool::Factory& connect, orm::Dialect d, std::vector<std::string> args, const orm::migrate::CliOptions& options) {
  args.insert(args.begin(), "app");
  std::vector<char*> argv;
  for(auto& a : args) argv.push_back(a.data());
  return orm::migrate::cli<>(static_cast<int>(argv.size()), argv.data(), d, connect, options);
}

namespace drifted {
enum class Kind { a, b };
struct Owner {
  [[= orm::primary_key]] std::int64_t id;
};
struct Item {
  [[= orm::primary_key]] std::int64_t id;
  [[ = orm::max_length(64), = orm::index ]] std::string name;
  [[= orm::default_sql("0")]] int qty;
  std::optional<std::string> note;
  Kind kind;
  [[= orm::references(^^Owner::id)]] std::optional<std::int64_t> owner;
};
} // namespace drifted

namespace legacy {
struct Person {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[= orm::max_length(64)]] std::string name;
};
} // namespace legacy

namespace defaults {
enum class Kind { a, b };
struct Value {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::default_sql("true")]] bool flag;
  [[= orm::default_sql("-3")]] int number;
  [[= orm::default_sql("1.5")]] double ratio;
  [[= orm::default_sql("1")]] orm::Decimal<10, 2> price;
  [[= orm::default_sql("'it''s'")]] std::string quoted;
  [[= orm::default_sql("'2020-01-02'")]] std::chrono::year_month_day day;
  [[= orm::default_sql("'b'")]] Kind kind;
};
struct Stamp {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::default_sql("CURRENT_TIMESTAMP")]] std::chrono::sys_time<std::chrono::microseconds> at;
};
} // namespace defaults

} // namespace

TEST_CASE("T-23: DEFAULT は定数だけを解析し、SQL の式は持ち込まない") {
  using orm::introspect::detail::parse_default;
  using orm::introspect::detail::render_default;
  const auto round = [](orm::Dialect d, const char* sql, bool numeric) -> std::string {
    const auto value = parse_default(d, sql, numeric);
    return value ? render_default(d, *value) : "rejected";
  };
  CHECK(round(orm::Dialect::postgres, "'draft'::character varying", false) == "'draft'");
  CHECK(round(orm::Dialect::postgres, "'-1'::integer", true) == "-1");
  CHECK(round(orm::Dialect::postgres, "now()", false) == "CURRENT_TIMESTAMP");
  CHECK(round(orm::Dialect::postgres, "NULL::text", false) == "");
  CHECK(round(orm::Dialect::sqlite, "0.00", true) == "0");
  CHECK(round(orm::Dialect::sqlite, "TRUE", true) == "1");
  CHECK(round(orm::Dialect::mysql, "current_timestamp(6)", false) == "CURRENT_TIMESTAMP(6)");
  CHECK(round(orm::Dialect::mysql, R"('a\'b\\')", false) == R"('a''b\\')");
  CHECK(round(orm::Dialect::sqlite, R"('a\')", false) == R"('a\')");
  // 文字列の列では、数値の表記を変えると値が変わる。
  CHECK(round(orm::Dialect::sqlite, "1.50", false) == "1.50");
  CHECK(round(orm::Dialect::sqlite, "1.50", true) == "1.5");
  // MySQL の escape は文字にする。制御文字になるものは書き出さない。
  CHECK(round(orm::Dialect::mysql, R"('a\nb')", false) == "rejected");
  CHECK(round(orm::Dialect::mysql, R"('a\%')", false) == R"('a\\%')");
  for(const char* sql : {"'a' || (SELECT x FROM y)", "1); DROP TABLE t; --", "abs(1)", "'a'::text || 'b'", "0, evil INTEGER", "current_timestamp ON UPDATE x", "'a\nb'"}) {
    CAPTURE(sql);
    CHECK(round(orm::Dialect::sqlite, sql, false) == "rejected");
  }
}

TEST_CASE("T-23: apply した DB を読むと差分がなく、pull した struct でも差分がない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      drop_all(db);
      test::Migrations m(db, "introspect", fixture_tables);
      m.step("init", fixture_schema());
      const auto d = db.dialect();

      auto report = orm::introspect::read(db);
      CHECK(report.warnings == Lines{});
      CHECK(compare(fixture_schema(), report.schema, d) == Lines{});
      CHECK(orm::migrate::drift(db, m.dir).differences == Lines{});

      const std::string models = header(report.schema, d, report.warnings);
      const orm::Schema pulled = compiled_schema(models);
      CHECK(report.warnings == Lines{});
      CHECK(compare(pulled, orm::introspect::read(db).schema, d) == Lines{});

      // 手順どおりに、pull した struct から migration を作って baseline にする。
      const auto dir = test::temp("adopted");
      REQUIRE(orm::migrate::generate(dir, "init", pulled, d));
      db.run("DELETE FROM _orm_migrations");
      CHECK(orm::migrate::baseline(db, dir) == "0001_init");
      CHECK(orm::migrate::apply(db, dir).empty());
      CHECK(orm::migrate::drift(db, dir).differences == Lines{});
      CHECK_FALSE(orm::migrate::generate(dir, "again", pulled, d));
      std::filesystem::remove_all(dir);
    }
  }
}

TEST_CASE("T-23: 各型の DEFAULT は、読んでも pull しても同じ値になる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      drop_all(db);
      test::Migrations m(db, "defaults", {"Value", "Stamp"});
      const auto d = db.dialect();
      // MySQL の DATETIME(6) の DEFAULT は CURRENT_TIMESTAMP(6) が必要で、SQLite はその書き方を受け付けない。
      const orm::Schema schema = d == orm::Dialect::mysql ? orm::schema_of<defaults::Value>() : orm::schema_of<defaults::Value, defaults::Stamp>();
      m.step("init", schema);
      CHECK(orm::migrate::drift(db, m.dir).differences == Lines{});
      auto report = orm::introspect::read(db);
      const orm::Schema pulled = compiled_schema(header(report.schema, d, report.warnings));
      CHECK(report.warnings == Lines{});
      CHECK(compare(pulled, report.schema, d) == Lines{});
      CHECK(compare(schema, pulled, d) == Lines{});
    }
  }
}

TEST_CASE("T-24: 手で変えた内容を drift が報告し、drift は何も変えない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      drop_all(db);
      test::Migrations m(db, "drift", {"Item", "Owner", "Extra"});
      CHECK_THROWS_WITH_AS(orm::migrate::drift(db, m.dir), doctest::Contains("no applied migration"), orm::Error);
      m.step("init", orm::schema_of<drifted::Owner, drifted::Item>());
      CHECK(orm::migrate::drift(db, m.dir).differences == Lines{});

      const auto d = db.dialect();
      const bool mysql = d == orm::Dialect::mysql, sqlite = d == orm::Dialect::sqlite;
      const auto sql = [&](std::string s) {
        if(mysql) std::ranges::replace(s, '"', '`');
        db.run(s);
      };
      sql(R"(ALTER TABLE "Item" ADD COLUMN "added" INTEGER)");
      sql(mysql ? R"(DROP INDEX "ix_Item_name" ON "Item")" : R"(DROP INDEX "ix_Item_name")");
      if(sqlite) {
        sql(R"(ALTER TABLE "Item" DROP COLUMN "note")");
        sql(R"(ALTER TABLE "Item" ADD COLUMN "note" INTEGER)");
      } else {
        sql(mysql ? R"(ALTER TABLE "Item" MODIFY COLUMN "note" BIGINT)" : R"(ALTER TABLE "Item" ALTER COLUMN "note" TYPE BIGINT USING NULL)");
        sql(R"(ALTER TABLE "Item" ALTER COLUMN "qty" SET DEFAULT 5)");
        sql(R"(ALTER TABLE "Item" DROP CONSTRAINT "ck_Item_kind")");
        sql(mysql ? R"(ALTER TABLE "Item" DROP FOREIGN KEY "fk_Item_owner")" : R"(ALTER TABLE "Item" DROP CONSTRAINT "fk_Item_owner")");
      }
      sql(R"(CREATE TABLE "Extra" ("id" INTEGER))");

      const auto before = test::catalog(db, {"Item", "Owner", "Extra"});
      const auto found = orm::migrate::drift(db, m.dir).differences;
      CAPTURE(found.size());
      for(const char* expected : {"extra column Item.added", "missing index (name) on Item", "type of Item.note", "extra table Extra"}) {
        CAPTURE(expected);
        CHECK(mentions(found, expected));
      }
      if(!sqlite)
        for(const char* expected : {"default of Item.qty", "CHECK of Item.kind", "foreign key of Item.owner"}) {
          CAPTURE(expected);
          CHECK(mentions(found, expected));
        }
      CHECK(found.size() == (sqlite ? 4 : 7));
      CHECK(test::catalog(db, {"Item", "Owner", "Extra"}) == before);
      CHECK(cli(backend.connect, d, {"drift"}, {.dir = m.dir}) == 1);
    }
  }
}

TEST_CASE("T-25: DB の名前や DEFAULT から pull しても、コードが注入されない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      const auto d = db.dialect();
      // NAME_MAX は PostgreSQL が 63 byte。どれも C++ の外へ出ようとする名前。
      const std::vector<std::string> tables{R"(a"); static_assert(false); ("`)", "class", "テーブル */ /* //", "back\\slash?\?/", "ctrl\nchar"};
      const std::vector<std::string> columns{"x\")]]; #error", "int", "NULL", "1st", "__reserved", ")\" R\"(", "a,b", "std", "new\nline", "class"};
      const auto q = [&](const std::string& s) { return orm::quote_ident(d, s); };
      drop_all(db);
      std::string hostile = "CREATE TABLE " + q(tables[0]) + " (";
      for(std::size_t i = 0; i < columns.size(); ++i) hostile += (i ? ", " : "") + q(columns[i]) + " INTEGER";
      db.run(hostile + ")");
      db.run("CREATE TABLE " + q(tables[1]) + " (id BIGINT NOT NULL PRIMARY KEY, a VARCHAR(100) DEFAULT '\"); #error \\\\ ?\?/', b INTEGER DEFAULT (1 + 1), c VARCHAR(20) DEFAULT 'x''); --', d " +
             (d == orm::Dialect::mysql ? "VARCHAR(255) CHARACTER SET utf8mb4 COLLATE utf8mb4_bin" : "TEXT") + std::string(")"));
      if(d != orm::Dialect::sqlite) db.run("ALTER TABLE " + q(tables[1]) + " ADD CONSTRAINT ck CHECK (d IN ('ok', 'bad }; int x; {'))");
      // MySQL は列に書いた REFERENCES を無視するので、テーブルの制約にする。
      db.run("CREATE TABLE " + q(tables[2]) + " (" + q("std") + " BIGINT NOT NULL PRIMARY KEY, " + q("orm") + " BIGINT, FOREIGN KEY (" + q("orm") + ") REFERENCES " + q(tables[1]) + " (id))");
      db.run("CREATE TABLE " + q(tables[3]) + " (id INTEGER)");
      db.run("CREATE TABLE " + q(tables[4]) + " (id INTEGER)");
      if(d == orm::Dialect::sqlite) {
        // SQLite の ALTER TABLE は CHECK を足せないので、作り直す。
        db.run("DROP TABLE " + q(tables[1]));
        db.run(
          "CREATE TABLE " + q(tables[1]) +
          " (id BIGINT NOT NULL PRIMARY KEY, a VARCHAR(100) DEFAULT '\"); #error \\\\ ?\?/', b INTEGER DEFAULT (1 + 1), c VARCHAR(20) DEFAULT 'x''); --', d TEXT CHECK (d IN ('ok', 'bad }; int x; "
          "{')))");
      }

      auto report = orm::introspect::read(db);
      const std::string models = header(report.schema, d, report.warnings);
      CHECK(std::ranges::all_of(models, [](unsigned char c) { return c == '\n' || (c >= 0x20 && c < 0x7f); }));
      CHECK(mentions(report.warnings, "unusable name"));
      CHECK(mentions(report.warnings, "ctrl\\x0achar"));
      CHECK(mentions(report.warnings, "new\\x0aline"));
      CHECK(mentions(report.warnings, "enum values are not C++ names"));
      CHECK(mentions(report.warnings, "default is not a short constant"));

      const orm::Schema pulled = compiled_schema(models);
      CHECK(pulled.size() == 4);
      for(std::size_t i = 0; i < 4; ++i) table_of(pulled, tables[i]);
      for(auto& name : columns) {
        CAPTURE(name);
        CHECK((table_of(pulled, tables[0]).find(name) != nullptr) == !name.contains('\n'));
      }
      const auto& second = table_of(pulled, tables[1]);
      // DEFAULT は、元の値を引用し直した定数になる。
      CHECK(second.find("a")->def == "'\"); #error \\\\ ?\?/'");
      CHECK(second.find("b")->def.empty());
      CHECK(second.find("c")->def == "'x''); --'");
      CHECK(table_of(pulled, tables[2]).find("orm")->ref_table == tables[1]);

      // pull した定義から作る migration は、そのまま適用できる SQL になる。
      drop_all(db);
      const auto dir = test::temp("hostile");
      REQUIRE(orm::migrate::generate(dir, "init", pulled, d));
      CHECK(orm::migrate::apply(db, dir).size() == 1);
      CHECK(orm::migrate::drift(db, dir).differences == Lines{});
      drop_all(db);
      std::filesystem::remove_all(dir);
    }
  }
}

TEST_CASE("baseline は既存の DB のデータとスキーマを変えない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      drop_all(db);
      test::Migrations m(db, "baseline", {"Person", "Other"});
      const auto d = db.dialect();
      const orm::Schema schema = orm::schema_of<legacy::Person>();
      CHECK_THROWS_WITH_AS(orm::migrate::baseline(db, m.dir), doctest::Contains("needs a migration"), orm::Error);
      // ORM を使わずに作られた DB を、同じ定義の migration で引き継ぐ。
      REQUIRE(orm::migrate::generate(m.dir, "init", schema, d));
      REQUIRE(orm::migrate::apply(db, m.dir).size() == 1);
      db.run("DROP TABLE _orm_migrations");
      db.insert(legacy::Person{0, "alice"});
      const auto state = test::catalog(db, {"Person"});
      const auto has_history = [&] { return orm::introspect::read(db).has_history; };

      // 違いがあれば、履歴テーブルも作らない。
      db.run("CREATE TABLE " + orm::quote_ident(d, "Other") + " (id INTEGER)");
      CHECK_THROWS_WITH_AS(orm::migrate::baseline(db, m.dir), doctest::Contains("extra table Other"), orm::Error);
      CHECK_FALSE(has_history());
      CHECK(cli(backend.connect, d, {"baseline"}, {.dir = m.dir}) == 1);
      CHECK_FALSE(has_history());
      CHECK(cli(backend.connect, d, {"baseline", "--allow-drift"}, {.dir = m.dir}) == 0);
      db.run("DROP TABLE " + orm::quote_ident(d, "Other"));

      CHECK(orm::migrate::apply(db, m.dir).empty());
      CHECK(test::catalog(db, {"Person"}) == state);
      CHECK(db.from<legacy::Person>().count() == 1);
      CHECK(cli(backend.connect, d, {"drift"}, {.dir = m.dir}) == 0);
      CHECK_THROWS_WITH_AS(orm::migrate::baseline(db, m.dir), doctest::Contains("empty migration history"), orm::Error);
      CHECK_THROWS_WITH_AS(orm::migrate::baseline(db, m.dir, true), doctest::Contains("empty migration history"), orm::Error);
      CHECK_THROWS_AS(db.transaction([&] { orm::migrate::baseline(db, m.dir); }), orm::Error);
    }
  }
}

TEST_CASE("baseline は、SQLite のテーブル作り直しで失われる項目があると失敗する") {
  for(const auto& backend : test::backends()) {
    if(std::string_view(backend.name) != "sqlite") continue;
    orm::Db db(backend.connect());
    drop_all(db);
    test::Migrations m(db, "lossy", {"Person"});
    REQUIRE(orm::migrate::generate(m.dir, "init", orm::schema_of<legacy::Person>(), db.dialect()));
    const std::string create = R"(CREATE TABLE "Person" ("id" INTEGER NOT NULL PRIMARY KEY AUTOINCREMENT, "name" VARCHAR(64) NOT NULL)";
    struct Lossy {
      const char* expected;
      std::vector<std::string> statements;
    };
    const Lossy cases[] = {
      {"trigger", {create + ")", R"(CREATE TRIGGER "tr" AFTER INSERT ON "Person" BEGIN SELECT 1; END)"}},
      {"partial index", {create + ")", R"(CREATE INDEX "part" ON "Person" ("name") WHERE "name" <> '')"}},
      {"generated or hidden column", {create + R"(, "g" TEXT AS ("name")))"}},
      {"unsupported CHECK", {create + R"(, CHECK (length("name") > 0)))"}},
      {"COLLATE", {create + " COLLATE NOCASE)"}},
      {"STRICT", {R"(CREATE TABLE "Person" ("id" INTEGER NOT NULL PRIMARY KEY, "name" TEXT NOT NULL) STRICT)"}},
    };
    for(auto& [expected, statements] : cases) {
      CAPTURE(expected);
      drop_all(db);
      for(auto& statement : statements) db.run(statement);
      CHECK_THROWS_WITH_AS(orm::migrate::baseline(db, m.dir), doctest::Contains(expected), orm::Error);
      CHECK_FALSE(orm::introspect::read(db).has_history);
    }
  }
}

TEST_CASE("MySQL の fk_ で始まる index を読み飛ばすときは警告する") {
  for(const auto& backend : test::backends()) {
    if(std::string_view(backend.name) != "mysql") continue;
    orm::Db db(backend.connect());
    drop_all(db);
    test::Migrations m(db, "fkindex", {"Person"});
    db.run("CREATE TABLE `Person` (id BIGINT, KEY fk_custom (id))");
    CHECK(mentions(orm::introspect::read(db).warnings, "fk_custom"));
  }
}

TEST_CASE("pull コマンドは、ファイルを書き出し、既存のファイルを上書きしない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      drop_all(db);
      test::Migrations m(db, "pull", {"Person"});
      m.step("init", orm::schema_of<legacy::Person>());
      const auto out = test::temp("pulled");
      CHECK(cli(backend.connect, db.dialect(), {"pull", out.string()}, {}) == 0);
      const std::string models = slurp(out / "models.hpp");
      CHECK(models.contains("struct Person {"));
      CHECK_FALSE(models.contains("_orm_migrations"));
      std::ofstream(out / "models.hpp") << "edited";
      CHECK(cli(backend.connect, db.dialect(), {"pull", out.string()}, {}) == 1);
      CHECK(slurp(out / "models.hpp") == "edited");
      // リンク先のない symlink をたどって、別の場所にファイルを作らない。
      std::filesystem::remove(out / "models.hpp");
      std::filesystem::create_symlink(out / "elsewhere", out / "models.hpp");
      CHECK(cli(backend.connect, db.dialect(), {"pull", out.string()}, {}) == 1);
      CHECK_FALSE(std::filesystem::exists(out / "elsewhere"));
      std::filesystem::remove_all(out);
    }
  }
}

TEST_CASE("seed は全体が 1 transaction で、失敗すると何も残らない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      drop_all(db);
      test::Migrations m(db, "seed", {"Person"});
      m.step("init", orm::schema_of<legacy::Person>());
      const auto run = [&](const orm::migrate::CliOptions& options) { return cli(backend.connect, db.dialect(), {"seed"}, options); };
      const auto count = [&] { return db.from<legacy::Person>().count(); };

      CHECK(run({}) == 1);
      // 例外、文の失敗、失敗を握りつぶした内側の transaction。
      CHECK(run({.seed = [](orm::Db& x) {
              x.insert(legacy::Person{0, "a"});
              throw std::runtime_error("boom");
            }}) == 1);
      CHECK(count() == 0);
      CHECK(run({.seed = [](orm::Db& x) {
              x.insert(legacy::Person{1, "a"});
              x.insert(legacy::Person{1, "duplicate"});
            }}) == 1);
      CHECK(count() == 0);
      CHECK(run({.seed = [](orm::Db& x) {
              x.insert(legacy::Person{1, "a"});
              try {
                x.transaction([&] { x.insert(legacy::Person{1, "duplicate"}); });
              } catch(const orm::UniqueViolation&) {
              }
              x.insert(legacy::Person{2, "b"});
            }}) == 0);
      CHECK(count() == 2);
    }
  }
}
