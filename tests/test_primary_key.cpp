// 主キーの変更 (4-3)。テスト戦略の T-18。
#include "test_catalog.hpp"

namespace {

// 自然キー (code) が主キー。Line が unique になる前の列を参照しないように、Line は code を参照する。
namespace natural {
struct Doc {
  [[ = orm::primary_key, = orm::max_length(64) ]] std::string code;
  int num;
};
struct Line {
  [[= orm::primary_key]] std::int64_t id;
  [[ = orm::references(^^Doc::code, orm::OnDelete::cascade), = orm::max_length(64) ]] std::string doc;
};
} // namespace natural
// 採番する id を主キーにする。code は unique にして参照を残す。
namespace surrogate {
struct Doc {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(64) ]] std::string code;
  int num;
};
struct Line {
  [[= orm::primary_key]] std::int64_t id;
  [[ = orm::references(^^Doc::code, orm::OnDelete::cascade), = orm::max_length(64) ]] std::string doc;
};
} // namespace surrogate

namespace single {
struct Pair {
  [[= orm::primary_key]] std::int64_t a;
  std::int64_t b;
  std::optional<std::int64_t> c;
};
} // namespace single
namespace composite {
struct Pair {
  [[= orm::primary_key]] std::int64_t a;
  [[= orm::primary_key]] std::int64_t b;
  std::optional<std::int64_t> c;
};
} // namespace composite
namespace on_b {
struct Pair {
  std::int64_t a;
  [[= orm::primary_key]] std::int64_t b;
  std::optional<std::int64_t> c;
};
} // namespace on_b
namespace on_c {
struct Pair {
  std::int64_t a;
  std::int64_t b;
  [[= orm::primary_key]] std::int64_t c;
};
} // namespace on_c
namespace keyless {
struct Pair {
  std::int64_t a;
  std::int64_t b;
  std::optional<std::int64_t> c;
};
} // namespace keyless

// 参照される主キーの列の型を広げる。FK の列も同時に広げる。
namespace narrow {
struct Head {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int32_t id;
};
struct Tail {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^Head::id)]] std::int32_t head;
};
} // namespace narrow
namespace wide {
struct Head {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
};
struct Tail {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^Head::id)]] std::int64_t head;
};
} // namespace wide

std::string pairs(orm::Db& db) {
  std::string out;
  for(auto& row : db.run("SELECT a, b FROM " + orm::quote_ident(db.dialect(), "Pair") + " ORDER BY a, b").rows) out += test::text_of(row[0]) + ":" + test::text_of(row[1]) + " ";
  return out;
}

} // namespace

TEST_CASE("主キーを自然キーから採番 id に変え、戻して、もう一度適用できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "surrogate", {"Line", "Doc"});
      const auto state = [&] { return test::catalog(db, {"Doc", "Line"}); };
      const auto doc = orm::quote_ident(db.dialect(), "Doc");
      m.step("a", orm::schema_of<natural::Line, natural::Doc>());
      const auto before = state();
      for(auto* code : {"x", "y", "z"}) db.insert(natural::Doc{code, 1});
      db.insert(natural::Line{1, "y"});

      m.step("b", orm::schema_of<surrogate::Line, surrogate::Doc>());
      const auto after = state();
      // 既存の行にも id が採番され、次の insert と重ならない。
      CHECK(test::scalar(db, "SELECT COUNT(DISTINCT id) FROM " + doc) == 3);
      CHECK(db.insert(surrogate::Doc{0, "w", 2}).id > 3);
      CHECK(db.from<surrogate::Line>().count() == 1);
      CHECK_THROWS_AS(db.insert(surrogate::Line{2, "nothing"}), orm::ForeignKeyViolation);

      CHECK(orm::migrate::rollback(db, m.dir, true) == "0002_b");
      CHECK(state() == before);
      CHECK(test::scalar(db, "SELECT COUNT(*) FROM " + doc) == 4);
      CHECK(db.from<natural::Line>().count() == 1);
      CHECK_THROWS_AS(db.insert(natural::Doc{"x", 9}), orm::UniqueViolation);

      CHECK(orm::migrate::apply(db, m.dir).size() == 1);
      CHECK(state() == after);
      CHECK(db.insert(surrogate::Doc{0, "v", 2}).id > 4);
      db.from<surrogate::Doc>().where(orm::col<^^surrogate::Doc::code> == "y").remove();
      CHECK(db.from<surrogate::Line>().count() == 0); // cascade が残っている
    }
  }
}

TEST_CASE("T-18: 主キーの追加、削除、複合化、付け替えでデータが残る") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "rekey", {"Pair"});
      const auto state = [&] { return test::catalog(db, {"Pair"}); };
      m.step("a", orm::schema_of<single::Pair>());
      db.insert(single::Pair{1, 10, std::nullopt});
      db.insert(single::Pair{2, 20, std::nullopt});
      std::vector<std::vector<std::string>> states{state()};

      m.step("b", orm::schema_of<composite::Pair>());
      states.push_back(state());
      db.insert(composite::Pair{1, 11, std::nullopt}); // a は一意でなくてよくなる
      CHECK_THROWS_AS(db.insert(composite::Pair{1, 11, std::nullopt}), orm::UniqueViolation);
      m.step("c", orm::schema_of<on_b::Pair>());
      states.push_back(state());
      CHECK_THROWS_AS(db.insert(on_b::Pair{9, 11, std::nullopt}), orm::UniqueViolation);
      m.step("d", orm::schema_of<keyless::Pair>());
      states.push_back(state());
      CHECK(pairs(db) == "1:10 1:11 2:20 ");

      // 戻すときは、行が主キーを満たしていれば成功する。
      CHECK(orm::migrate::rollback(db, m.dir, true) == "0004_d");
      CHECK(state() == states[2]);
      CHECK(orm::migrate::rollback(db, m.dir, true) == "0003_c");
      CHECK(state() == states[1]);
      CHECK(pairs(db) == "1:10 1:11 2:20 ");
      CHECK(orm::migrate::apply(db, m.dir).size() == 2);
      CHECK(state() == states[3]);
    }
  }
}

TEST_CASE("T-18: 行が満たせない主キーへの変更は失敗し、行が残る") {
  const std::pair<const char*, orm::Schema> cases[] = {
    {"duplicate", orm::schema_of<on_b::Pair>()}, // b が重複する
    {"null", orm::schema_of<on_c::Pair>()},      // c に NULL がある
  };
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      for(const auto& [label, next] : cases) {
        CAPTURE(label);
        orm::Db db(backend.connect());
        test::Migrations m(db, "rekey_fail", {"Pair"});
        m.step("a", orm::schema_of<single::Pair>());
        db.insert(single::Pair{1, 10, std::nullopt});
        db.insert(single::Pair{2, 10, 5});
        REQUIRE(orm::migrate::generate(m.dir, "b", next, db.dialect(), true).has_value());
        CHECK_THROWS_AS(orm::migrate::apply(db, m.dir), orm::Error);
        CHECK(pairs(db) == "1:10 2:10 ");
        CHECK(test::scalar(db, "SELECT COUNT(c) FROM " + orm::quote_ident(db.dialect(), "Pair")) == 1);
        // MySQL は DDL を戻せないので、失敗を記録して以降を止める。
        if(db.dialect() == orm::Dialect::mysql) CHECK_THROWS_WITH_AS(orm::migrate::apply(db, m.dir), doctest::Contains("halfway"), orm::Error);
      }
    }
  }
}

TEST_CASE("主キーの変更は許可がなければ生成しない。参照先が unique でなくなる変更は生成しない") {
  struct Doc {
    [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
    [[= orm::max_length(64)]] std::string code;
    int num;
  };
  for(auto d : {orm::Dialect::sqlite, orm::Dialect::postgres, orm::Dialect::mysql}) {
    const auto dir = test::temp("rekey_refused");
    orm::migrate::generate(dir, "a", orm::schema_of<natural::Line, natural::Doc>(), d);
    CHECK_THROWS_WITH_AS(orm::migrate::generate(dir, "b", orm::schema_of<surrogate::Line, surrogate::Doc>(), d), doctest::Contains("change primary key"), orm::Error);
    auto lost = orm::schema_of<natural::Line, Doc>();
    CHECK_THROWS_WITH_AS(orm::migrate::generate(dir, "b", lost, d, true), doctest::Contains("no longer unique"), orm::Error);
    std::filesystem::remove_all(dir);
  }
}

TEST_CASE("参照される主キーと FK の型を同時に広げても、行と FK が残る") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "widen", {"Tail", "Head"});
      m.step("a", orm::schema_of<narrow::Tail, narrow::Head>());
      const auto head = db.insert(narrow::Head{0});
      db.insert(narrow::Tail{1, head.id});
      // SQLite は int32 と int64 が同じ型なので、差分がない。
      if(db.dialect() == orm::Dialect::sqlite) continue;
      m.step("b", orm::schema_of<wide::Tail, wide::Head>());
      CHECK(db.from<wide::Tail>().count() == 1);
      CHECK_THROWS_AS(db.insert(wide::Tail{2, 999}), orm::ForeignKeyViolation);
      CHECK(orm::migrate::rollback(db, m.dir, true) == "0002_b");
      CHECK(db.from<narrow::Tail>().count() == 1);
      CHECK_THROWS_AS(db.insert(narrow::Tail{2, 999}), orm::ForeignKeyViolation);
    }
  }
}

TEST_CASE("引用符や $ を含むテーブル名でも主キーを変更できる") {
  const char* name = "k'ey \"$orm$ ?表";
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "rekey_hostile", {name});
      auto schema = orm::schema_of<single::Pair>();
      schema[0].name = name;
      m.step("a", schema);
      db.run("INSERT INTO " + orm::quote_ident(db.dialect(), name) + " (a, b) VALUES (1, 2)");
      auto next = orm::schema_of<composite::Pair>();
      next[0].name = name;
      m.step("b", next);
      CHECK(test::scalar(db, "SELECT COUNT(*) FROM " + orm::quote_ident(db.dialect(), name)) == 1);
      CHECK(orm::migrate::rollback(db, m.dir, true) == "0002_b");
    }
  }
}

namespace {
namespace loose {
struct Cell {
  [[= orm::primary_key]] std::int64_t id;
  std::optional<std::string> note;
  [[= orm::max_length(16)]] std::string amount;
};
} // namespace loose
namespace required {
struct Cell {
  [[= orm::primary_key]] std::int64_t id;
  std::string note;
  [[= orm::max_length(16)]] std::string amount;
};
} // namespace required
namespace numeric {
struct Cell {
  [[= orm::primary_key]] std::int64_t id;
  std::optional<std::string> note;
  std::int64_t amount;
};
} // namespace numeric
} // namespace

TEST_CASE("T-18: 既存の行で失敗する NOT NULL 化と型変更は、行を残す") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      for(const bool retype : {false, true}) {
        CAPTURE(retype);
        orm::Db db(backend.connect());
        test::Migrations m(db, "tighten", {"Cell"});
        m.step("a", orm::schema_of<loose::Cell>());
        db.insert(loose::Cell{1, std::nullopt, "abc"});
        const auto next = retype ? orm::schema_of<numeric::Cell>() : orm::schema_of<required::Cell>();
        CHECK_THROWS_WITH_AS(orm::migrate::generate(m.dir, "b", next, db.dialect()), doctest::Contains("destructive"), orm::Error);
        REQUIRE(orm::migrate::generate(m.dir, "b", next, db.dialect(), true).has_value());
        // SQLite は数値にできない文字列をそのまま保持するので、型変更は成功する。
        if(retype && db.dialect() == orm::Dialect::sqlite)
          CHECK(orm::migrate::apply(db, m.dir).size() == 1);
        else
          CHECK_THROWS_AS(orm::migrate::apply(db, m.dir), orm::Error);
        const auto row = db.run("SELECT id, note, amount FROM " + orm::quote_ident(db.dialect(), "Cell")).rows;
        REQUIRE(row.size() == 1);
        CHECK(std::holds_alternative<std::monostate>(row[0][1]));
        CHECK(test::text_of(row[0][2]) == "abc");
      }
    }
  }
}

namespace {
namespace defaulted {
struct Flag {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::default_sql("'7'")]] std::string value;
};
} // namespace defaulted
namespace redefaulted {
struct Flag {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::default_sql("7")]] std::int64_t value;
};
} // namespace redefaulted
} // namespace

TEST_CASE("DEFAULT のある列の型を変えて、戻せる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "retype_default", {"Flag"});
      m.step("a", orm::schema_of<defaulted::Flag>());
      db.insert(defaulted::Flag{1, "42"});
      const auto before = test::catalog(db, {"Flag"});
      m.step("b", orm::schema_of<redefaulted::Flag>());
      CHECK(db.from<redefaulted::Flag>().first()->value == 42);
      CHECK(orm::migrate::rollback(db, m.dir, true) == "0002_b");
      CHECK(test::catalog(db, {"Flag"}) == before);
      CHECK(db.from<defaulted::Flag>().first()->value == "42");
    }
  }
}

namespace {
namespace linked {
struct Base {
  [[= orm::primary_key]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(32) ]] std::string code;
};
struct Leaf {
  [[= orm::primary_key]] std::int64_t id;
  [[ = orm::references(^^Base::code), = orm::max_length(32) ]] std::string base;
};
} // namespace linked
namespace renamed_base {
struct[[ = orm::table("Root"), = orm::renamed_from("Base") ]] Base {
  [[= orm::primary_key]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(32) ]] std::string code;
};
} // namespace renamed_base
} // namespace

TEST_CASE("参照元のテーブルを削除し、参照先を rename できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "drop_child", {"Leaf", "Base", "Root"});
      m.step("a", orm::schema_of<linked::Leaf, linked::Base>());
      db.insert(linked::Base{1, "x"});
      m.step("b", orm::schema_of<renamed_base::Base>());
      CHECK(db.from<renamed_base::Base>().count() == 1);
      CHECK(orm::migrate::rollback(db, m.dir, true) == "0002_b");
      CHECK(db.from<linked::Base>().count() == 1);
      CHECK_THROWS_AS(db.insert(linked::Leaf{1, "none"}), orm::ForeignKeyViolation);
    }
  }
}

namespace {
namespace unkeyed_text {
struct Code {
  std::optional<std::string> code;
};
} // namespace unkeyed_text
namespace keyed_text {
struct Code {
  [[= orm::primary_key]] std::string code;
};
} // namespace keyed_text
} // namespace

TEST_CASE("T-18: 文字列の主キーへの変更は、NULL の行を別の値に置き換えずに失敗する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "rekey_text_null", {"Code"});
      m.step("a", orm::schema_of<unkeyed_text::Code>());
      db.insert(unkeyed_text::Code{std::nullopt});
      REQUIRE(orm::migrate::generate(m.dir, "b", orm::schema_of<keyed_text::Code>(), db.dialect(), true).has_value());
      CHECK_THROWS_AS(orm::migrate::apply(db, m.dir), orm::Error);
      CHECK(test::scalar(db, "SELECT COUNT(*) FROM " + orm::quote_ident(db.dialect(), "Code") + " WHERE code IS NULL") == 1);
    }
  }
}
