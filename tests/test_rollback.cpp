// down.sql と rollback (4-2)。テスト戦略の T-17。
#include <fstream>

#include "test_catalog.hpp"

using orm::col;

namespace {

namespace a {
struct Owner {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[= orm::max_length(64)]] std::string name;
  int age;
  std::optional<std::string> nick;
};
struct Item {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::references(^^Owner::id, orm::OnDelete::cascade), = orm::index ]] std::int64_t owner_id;
  [[= orm::max_length(64)]] std::string title;
};
} // namespace a

// テーブルと列の rename、型変更、DEFAULT の追加 (SQLite は作り直し)、列と index とテーブルの追加。
namespace b {
enum class Kind { x, y };
struct[[ = orm::table("Person"), = orm::renamed_from("Owner") ]] Owner {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::max_length(64), = orm::renamed_from("name"), = orm::index ]] std::string full_name;
  [[= orm::default_sql("0")]] std::int64_t age;
  std::optional<std::string> nick;
  std::optional<std::string> bio;
};
struct Item {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::references(^^Owner::id, orm::OnDelete::cascade), = orm::index ]] std::int64_t owner_id;
  [[= orm::max_length(64)]] std::string title;
  [[= orm::default_sql("'x'")]] std::optional<Kind> kind;
};
struct Tag {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^Owner::id)]] std::int64_t owner_id;
};
} // namespace b

std::string rows(orm::Db& db, const std::string& sql) {
  std::string out;
  for(auto& row : db.run(sql).rows) {
    for(auto& v : row) out += test::text_of(v) + ",";
    out += ";";
  }
  return out;
}
std::string q(orm::Db& db, const char* name) {
  return orm::quote_ident(db.dialect(), name);
}

} // namespace

TEST_CASE("T-17: up → down → up でスキーマが一致し、rename した列と残る列のデータが残る") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "roundtrip", {"Tag", "Item", "Person", "Owner"});
      const auto state = [&] { return test::catalog(db, {"Owner", "Person", "Item", "Tag"}); };

      CHECK_FALSE(orm::migrate::rollback(db, m.dir).has_value());
      m.step("a", orm::schema_of<a::Item, a::Owner>());
      const auto before = state();
      db.insert(a::Owner{0, "alice", 30, "al"});
      db.insert(a::Owner{0, "bob", 40, std::nullopt});
      db.insert(a::Item{0, 1, "one"});
      db.insert(a::Item{0, 2, "two"});

      m.step("b", orm::schema_of<b::Tag, b::Item, b::Owner>());
      const auto after = state();
      CHECK(before != after);
      const auto people = "SELECT id, full_name, age, nick FROM " + q(db, "Person") + " ORDER BY id";
      const auto owners = "SELECT id, name, age, nick FROM " + q(db, "Owner") + " ORDER BY id";
      const auto items = "SELECT id, owner_id, title FROM " + q(db, "Item") + " ORDER BY id";
      CHECK(rows(db, people) == "1,alice,30,al,;2,bob,40,NULL,;");

      // テーブルと列が消えるので、許可がなければ何も変えない。
      CHECK_THROWS_WITH_AS(orm::migrate::rollback(db, m.dir), doctest::Contains("--allow-data-loss"), orm::Error);
      CHECK(state() == after);
      CHECK(orm::migrate::apply(db, m.dir).empty());

      CHECK(orm::migrate::rollback(db, m.dir, true) == "0002_b");
      CHECK(state() == before);
      CHECK(rows(db, owners) == "1,alice,30,al,;2,bob,40,NULL,;");
      CHECK(rows(db, items) == "1,1,one,;2,2,two,;");

      CHECK(orm::migrate::apply(db, m.dir) == std::vector<std::string>{"0002_b"});
      CHECK(state() == after);
      CHECK(rows(db, people) == "1,alice,30,al,;2,bob,40,NULL,;");
      CHECK(rows(db, items) == "1,1,one,;2,2,two,;");

      // 全部戻してから、もう一度適用できる。
      CHECK(orm::migrate::rollback(db, m.dir, true) == "0002_b");
      CHECK_THROWS_AS(orm::migrate::rollback(db, m.dir), orm::Error);
      CHECK(orm::migrate::rollback(db, m.dir, true) == "0001_a");
      CHECK(state().empty());
      CHECK_FALSE(orm::migrate::rollback(db, m.dir, true).has_value());
      CHECK(orm::migrate::apply(db, m.dir).size() == 2);
      CHECK(state() == after);
    }
  }
}

namespace {
namespace keep {
struct Note {
  [[= orm::primary_key]] std::int64_t id;
  std::string body;
};
} // namespace keep
namespace dropped {
struct Note {
  [[= orm::primary_key]] std::int64_t id;
};
} // namespace dropped
namespace reused {
struct Note {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::renamed_from("body")]] std::string text;
  std::optional<std::string> body;
};
} // namespace reused
namespace reused_table {
struct[[ = orm::table("Memo"), = orm::renamed_from("Note") ]] Memo {
  [[= orm::primary_key]] std::int64_t id;
  std::string body;
};
struct Note {
  [[= orm::primary_key]] std::int64_t id;
};
} // namespace reused_table
} // namespace

TEST_CASE("戻せない migration の rollback は、理由を出して何も変えない") {
  const std::pair<const char*, orm::Schema> cases[] = {
    {"new NOT NULL column", orm::schema_of<dropped::Note>()},
    {"renamed column is reused", orm::schema_of<reused::Note>()},
    {"renamed table is reused", orm::schema_of<reused_table::Note, reused_table::Memo>()},
  };
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      for(const auto& [reason, next] : cases) {
        orm::Db db(backend.connect());
        test::Migrations m(db, "irreversible", {"Note", "Memo"});
        m.step("a", orm::schema_of<keep::Note>());
        db.insert(keep::Note{1, "keep me"});
        m.step("b", next);
        const auto after = test::catalog(db, {"Note", "Memo"});
        CHECK_THROWS_WITH_AS(orm::migrate::rollback(db, m.dir, true), doctest::Contains(reason), orm::Error);
        CHECK(test::catalog(db, {"Note", "Memo"}) == after);
        CHECK(orm::migrate::apply(db, m.dir).empty());
      }
    }
  }
}

TEST_CASE("rollback は書き換えた up.sql、ない down.sql、transaction の中を拒否する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "rollback_guard", {"Note"});
      m.step("a", orm::schema_of<keep::Note>());
      const auto before = test::catalog(db, {"Note"});
      db.transaction([&] { CHECK_THROWS_AS(orm::migrate::rollback(db, m.dir, true), orm::Error); });
      const auto down = m.dir / "0001_a" / "down.sql";
      std::filesystem::rename(down, m.dir / "0001_a" / "down.bak");
      CHECK_THROWS_WITH_AS(orm::migrate::rollback(db, m.dir, true), doctest::Contains("down.sql not found"), orm::Error);
      std::filesystem::rename(m.dir / "0001_a" / "down.bak", down);
      std::ofstream(m.dir / "0001_a" / "up.sql", std::ios::app) << "-- edited\n";
      CHECK_THROWS_WITH_AS(orm::migrate::rollback(db, m.dir, true), doctest::Contains("modified"), orm::Error);
      CHECK(test::catalog(db, {"Note"}) == before);
    }
  }
}

namespace {
namespace two_columns {
struct Note {
  [[= orm::primary_key]] std::int64_t id;
  std::string a;
  std::string b;
};
} // namespace two_columns
namespace replaced_column {
struct Note {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::renamed_from("b")]] std::string a;
};
} // namespace replaced_column
namespace two_tables {
struct Note {
  [[= orm::primary_key]] std::int64_t id;
};
struct Memo {
  [[= orm::primary_key]] std::int64_t id;
};
} // namespace two_tables
namespace replaced_table {
struct[[ = orm::table("Memo"), = orm::renamed_from("Note") ]] Memo {
  [[= orm::primary_key]] std::int64_t id;
};
} // namespace replaced_table
} // namespace

// rename を黙って無視すると、rename 元の列やテーブルのデータが削除される。
TEST_CASE("rename 先の名前がすでにある rename は、生成しない") {
  for(auto d : {orm::Dialect::sqlite, orm::Dialect::postgres, orm::Dialect::mysql}) {
    const auto dir = test::temp("rename_conflict");
    orm::migrate::generate(dir, "a", orm::schema_of<two_columns::Note, two_tables::Memo>(), d);
    CHECK_THROWS_WITH_AS(orm::migrate::generate(dir, "b", orm::schema_of<replaced_column::Note, two_tables::Memo>(), d, true), doctest::Contains("rename target already exists: Note.a"), orm::Error);
    std::filesystem::remove_all(dir);
    orm::migrate::generate(dir, "a", orm::schema_of<two_tables::Note, two_tables::Memo>(), d);
    CHECK_THROWS_WITH_AS(orm::migrate::generate(dir, "b", orm::schema_of<replaced_table::Memo>(), d, true), doctest::Contains("rename target already exists: Memo"), orm::Error);
    std::filesystem::remove_all(dir);
  }
}

// 区切りの行がない文は実行されないので、履歴だけが進まないように拒否する。
TEST_CASE("区切りの前に SQL を書いた down.sql と up.sql は拒否する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "no_breakpoint", {"Note"});
      m.step("a", orm::schema_of<keep::Note>());
      const auto before = test::catalog(db, {"Note"});
      const auto down = m.dir / "0001_a" / "down.sql";
      std::string head;
      std::getline(std::ifstream(down) >> std::ws, head);
      std::ofstream(down) << head << "\nDROP TABLE " << q(db, "Note") << ";\n";
      CHECK_THROWS_WITH_AS(orm::migrate::rollback(db, m.dir, true), doctest::Contains("statement-breakpoint"), orm::Error);
      CHECK(test::catalog(db, {"Note"}) == before);
      CHECK(orm::migrate::apply(db, m.dir).empty());
    }
  }
}

TEST_CASE("適用済みより前の名前の migration は適用しない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "out_of_order", {"Note"});
      m.step("a", orm::schema_of<keep::Note>());
      std::filesystem::copy(m.dir / "0001_a", m.dir / "0000_late", std::filesystem::copy_options::recursive);
      CHECK_THROWS_WITH_AS(orm::migrate::apply(db, m.dir), doctest::Contains("older than an applied one"), orm::Error);
    }
  }
}

#ifdef ORM_WITH_SQLITE
TEST_CASE("CLI の rollback は --allow-data-loss がないとテーブルを消さない") {
  const auto dir = test::temp("cli_rollback");
  const auto file = test::temp("cli_rollback.sqlite").string();
  const std::function<std::unique_ptr<orm::Driver>()> connect = [&] { return orm::sqlite(file); };
  const auto run = [&](std::vector<std::string> args) {
    args.insert(args.begin(), "app");
    std::vector<char*> argv;
    for(auto& a : args) argv.push_back(a.data());
    return orm::migrate::cli<keep::Note>(static_cast<int>(argv.size()), argv.data(), orm::Dialect::sqlite, connect, dir);
  };
  CHECK(run({"generate", "a"}) == 0);
  CHECK(run({"apply"}) == 0);
  CHECK(run({"rollback"}) == 1);
  CHECK(run({"rollback", "--force"}) == 2);
  CHECK(run({"rollback", "--allow-data-loss"}) == 0);
  CHECK(run({"rollback"}) == 0);
  std::filesystem::remove_all(dir);
  std::filesystem::remove(file);
}
#endif
