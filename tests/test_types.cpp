#include <chrono>

#include "orm/migrate.hpp"
#include "test_util.hpp"

using orm::col;
using namespace std::chrono;

namespace {

// モデルのテーブルを作り直す。
template <class... Models> void create(orm::Db& db, const std::string& label) {
  test::drop_tables(db, {orm::table_name<Models>..., "_orm_migrations"});
  const auto dir = test::temp("types_" + label);
  orm::migrate::generate(dir, "init", orm::schema_of<Models...>(), db.dialect());
  orm::migrate::apply(db, dir);
  std::filesystem::remove_all(dir);
}

struct Times {
  [[= orm::primary_key]] std::int64_t id;
  sys_time<microseconds> at;
  local_time<microseconds> local;
  year_month_day day;
  microseconds time;
  std::optional<sys_time<microseconds>> maybe_at;
  std::optional<year_month_day> maybe_day;
};

enum class Role { member, admin };
struct Account {
  [[= orm::primary_key]] std::int64_t id;
  Role role;
  std::optional<Role> sub;
};

// 列挙子の追加 (e2) と、列の追加、列の rename (e3)
namespace e1 {
enum class Kind { a, b };
struct Item {
  [[= orm::primary_key]] std::int64_t id;
  Kind kind;
};
} // namespace e1
namespace e2 {
enum class Kind { a, b, c };
struct Item {
  [[= orm::primary_key]] std::int64_t id;
  Kind kind;
  std::optional<Kind> other;
};
} // namespace e2
namespace e3 {
struct Item {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::renamed_from("kind")]] e2::Kind type;
};
} // namespace e3
namespace e4 {
struct Item {
  [[= orm::primary_key]] std::int64_t id;
  e1::Kind type;
};
} // namespace e4

using Money = orm::Decimal<12, 2>;
struct Wallet {
  [[= orm::primary_key]] std::int64_t id;
  Money balance;
  std::optional<orm::Decimal<18, 0>> big;
  orm::Decimal<18, 18> tiny;
};
struct Total {
  Money total;
};

struct Doc {
  [[= orm::primary_key]] orm::Uuid id;
  std::optional<orm::Uuid> parent;
  orm::Json body;
  std::optional<orm::Json> extra;
};

// 列名指定と複合 index / unique。n2 で追加、n3 で列の rename、n4 で削除する。
namespace n1 {
struct User {
  [[= orm::primary_key]] std::int64_t id;
};
struct[[= orm::table("entry")]] Entry {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^User::id, orm::OnDelete::cascade)]] std::int64_t author_id;
  [[= orm::column("user-title")]] std::string title;
  std::string slug;
};
} // namespace n1
namespace n2 {
using n1::User;
struct[[ = orm::table("entry"), = orm::composite_unique("author_id,user-title"), = orm::composite_index("user-title,slug") ]] Entry {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^User::id, orm::OnDelete::cascade)]] std::int64_t author_id;
  [[= orm::column("user-title")]] std::string title;
  std::string slug;
};
} // namespace n2
namespace n3 {
using n1::User;
struct[[ = orm::table("entry"), = orm::composite_unique("author_id,headline"), = orm::composite_index("headline,slug") ]] Entry {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^User::id, orm::OnDelete::cascade)]] std::int64_t author_id;
  [[ = orm::column("headline"), = orm::renamed_from("user-title") ]] std::string title;
  std::string slug;
};
} // namespace n3
namespace n4 {
using n1::User;
struct[[= orm::table("entry")]] Entry {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^User::id, orm::OnDelete::cascade)]] std::int64_t author_id;
  [[= orm::column("headline")]] std::string title;
  std::string slug;
};
} // namespace n4

// 文字列の列を enum と Uuid にし、CHECK を持つテーブルを rename する。
namespace c1 {
struct[[= orm::table("conv")]] Conv {
  [[= orm::primary_key]] std::int64_t id;
  std::string kind;
  std::string key;
};
} // namespace c1
namespace c2 {
struct[[= orm::table("conv")]] Conv {
  [[= orm::primary_key]] std::int64_t id;
  e1::Kind kind;
  orm::Uuid key;
};
} // namespace c2
namespace c3 {
struct[[ = orm::table("conv2"), = orm::renamed_from("conv") ]] Conv {
  [[= orm::primary_key]] std::int64_t id;
  e2::Kind kind;
  orm::Uuid key;
};
} // namespace c3

} // namespace

TEST_CASE("文字列から enum / Uuid への型変更と、CHECK のあるテーブルの rename") {
  const auto key = orm::Uuid::v7();
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::drop_tables(db, {"conv", "conv2", "_orm_migrations"});
      const auto dir = test::temp(std::string("conv_") + backend.name);
      const auto step = [&](const char* name, const orm::Schema& s) {
        CHECK(orm::migrate::generate(dir, name, s, db.dialect(), true).has_value());
        CHECK(orm::migrate::apply(db, dir).size() == 1);
        CHECK_FALSE(orm::migrate::generate(dir, "again", s, db.dialect()).has_value());
      };
      step("a", orm::schema_of<c1::Conv>());
      db.insert(c1::Conv{1, "b", key.str()});
      step("b", orm::schema_of<c2::Conv>());
      CHECK(db.from<c2::Conv>().where(col<^^c2::Conv::key> == key).first()->kind == e1::Kind::b);
      step("c", orm::schema_of<c3::Conv>());
      db.insert(c3::Conv{2, e2::Kind::c, key});
      CHECK(db.from<c3::Conv>().count() == 2);
      CHECK_THROWS_AS(db.query("INSERT INTO conv2 VALUES (3, 'z', '')"), orm::Error);
      std::filesystem::remove_all(dir);
      test::drop_tables(db, {"conv2", "_orm_migrations"});
    }
  }
}

TEST_CASE("列名指定と複合 index / unique の追加、列の rename、削除が migration できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::drop_tables(db, {"Post", "entry", "User", "_orm_migrations"});
      const auto dir = test::temp(std::string("index_") + backend.name);
      const auto step = [&](const char* name, const orm::Schema& s, bool force) {
        CHECK(orm::migrate::generate(dir, name, s, db.dialect(), force).has_value());
        CHECK(orm::migrate::apply(db, dir).size() == 1);
        CHECK_FALSE(orm::migrate::generate(dir, "again", s, db.dialect()).has_value());
      };
      // MySQL は index を付ける文字列の列が LONGTEXT から VARCHAR(255) に変わる (型変更)。
      const bool mysql = db.dialect() == orm::Dialect::mysql;
      step("a", orm::schema_of<n1::Entry, n1::User>(), false);
      db.insert(n1::User{1});
      db.insert(n1::Entry{1, 1, "t", "s"});
      step("b", orm::schema_of<n2::Entry, n2::User>(), mysql);
      const n2::Entry dup{2, 1, "t", "other"};
      CHECK_THROWS_AS(db.insert(dup), orm::Error);
      step("c", orm::schema_of<n3::Entry, n3::User>(), false);
      CHECK(db.from<n3::Entry>().where(col<^^n3::Entry::title> == "t").count() == 1);
      const n3::Entry renamed{2, 1, "t", "other"};
      CHECK_THROWS_AS(db.insert(renamed), orm::Error);
      step("d", orm::schema_of<n4::Entry, n4::User>(), mysql);
      db.insert(n4::Entry{2, 1, "t", "other"});
      const n4::Entry orphan{3, 99, "t", "s"};
      CHECK_THROWS_AS(db.insert(orphan), orm::Error); // FK は残る
      struct Row {
        std::int64_t n;
      };
      CHECK(db.query_as<Row>("SELECT COUNT(*) AS n FROM entry").at(0).n == 2);
      std::filesystem::remove_all(dir);
      test::drop_tables(db, {"Post", "entry", "User", "_orm_migrations"});
    }
  }
}

TEST_CASE("snapshot は enum、Decimal、複合 index を保持する") {
  const auto schema = orm::schema_of<Account, Wallet, n2::Entry, n2::User>();
  const auto text = orm::migrate::serialize(schema);
  const auto read = orm::migrate::parse(text);
  CHECK(orm::migrate::serialize(read) == text);
  CHECK(read.at(0).columns.at(1).values == std::vector<std::string>{"member", "admin"});
  CHECK(read.at(1).columns.at(1).precision == 12);
  CHECK(read.at(1).columns.at(1).scale == 2);
  CHECK(read.at(2).indexes == schema.at(2).indexes);
  CHECK(read.at(2).indexes.size() == 2);
}

TEST_CASE("Uuid の parse と v7") {
  const std::string text = "0190f5e0-7b3a-7cde-8f01-23456789abcd";
  CHECK(orm::Uuid::parse(text).str() == text);
  CHECK(orm::Uuid::parse("0190F5E0-7B3A-7CDE-8F01-23456789ABCD").str() == text);
  for(const char* bad : {"", "0190f5e07b3a7cde8f0123456789abcd", "0190f5e0-7b3a-7cde-8f01-23456789abcg", "0190f5e0 7b3a-7cde-8f01-23456789abcd"}) CHECK_THROWS_AS(orm::Uuid::parse(bad), orm::Error);
  const auto a = orm::Uuid::v7(), b = orm::Uuid::v7();
  CHECK(a != b);
  CHECK((a.bytes[6] >> 4) == 7);
  CHECK((a.bytes[8] >> 6) == 2);
}

TEST_CASE("Uuid と Json は NULL を含めて往復し、不正な JSON は例外") {
  const auto first = orm::Uuid::v7(), second = orm::Uuid::v7();
  // PostgreSQL の JSONB と MySQL は表記を整えるので、整えた後の形で書く。
  const orm::Json body{R"({"a": [1, "x?"]})"};
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      create<Doc>(db, backend.name);
      CHECK(db.insert(Doc{first, {}, body, {}}).id == first);
      db.insert(Doc{second, first, orm::Json{"[]"}, body});
      const auto a = db.from<Doc>().where(col<^^Doc::id> == first).first();
      REQUIRE(a.has_value());
      CHECK(a->body == body);
      CHECK_FALSE(a->parent.has_value());
      CHECK_FALSE(a->extra.has_value());
      const auto b = db.from<Doc>().where(col<^^Doc::parent> == first).first();
      REQUIRE(b.has_value());
      CHECK(b->id == second);
      CHECK(b->extra == body);
      for(const char* bad : {"", "{", "{'a': 1}"}) {
        const Doc doc{orm::Uuid::v7(), {}, orm::Json{bad}, {}};
        CHECK_THROWS_AS(db.insert(doc), orm::Error);
      }
      CHECK(db.from<Doc>().count() == 2);
      test::drop_tables(db, {"Doc", "_orm_migrations"});
    }
  }
}

TEST_CASE("Decimal の文字列表現と桁あふれ") {
  CHECK(Money::parse("10.5").raw() == 1050);
  CHECK(Money::parse("-0.05").str() == "-0.05");
  CHECK(Money::parse("7.5000").str() == "7.50");
  CHECK(orm::Decimal<5, 0>::parse("-42").str() == "-42");
  for(const char* bad : {"", "-", ".5", "1.", "1.001", "1e3", " 1", "+1", "10000000000", "99999999999999999999"}) CHECK_THROWS_AS(Money::parse(bad), orm::Error);
  const auto max = Money::parse("9999999999.99");
  CHECK_THROWS_AS(max + Money::parse("0.01"), orm::Error);
  CHECK_THROWS_AS(Money::from_raw(-max.raw() - 1), orm::Error);
}

TEST_CASE("Decimal は往復し、大小比較と合計が一致する") {
  const auto large = orm::Decimal<18, 0>::parse("999999999999999999");
  const auto tiny = orm::Decimal<18, 18>::parse("0.123456789012345678");
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      create<Wallet>(db, backend.name);
      CHECK(db.insert(Wallet{1, Money::parse("10.50"), large, tiny}).balance == Money::parse("10.5"));
      db.insert(Wallet{2, Money::parse("9.99"), {}, {}});
      db.insert(Wallet{3, Money::parse("-100.01"), large - orm::Decimal<18, 0>::from_raw(1), {}});

      const auto read = db.from<Wallet>().where(col<^^Wallet::id> == 1).first();
      REQUIRE(read.has_value());
      CHECK(read->big == large);
      CHECK(read->tiny == tiny);
      // 17 桁を超えても丸めずに比較する。
      CHECK(db.from<Wallet>().where(col<^^Wallet::big> == large).count() == 1);
      CHECK(db.from<Wallet>().where(col<^^Wallet::tiny> == tiny).count() == 1);
      CHECK(db.from<Wallet>().where(col<^^Wallet::balance> > Money::parse("9.99")).count() == 1);
      CHECK(db.from<Wallet>().where(col<^^Wallet::balance>.in({Money::parse("9.99"), Money::parse("10.50")})).count() == 2);
      CHECK(db.from<Wallet>().order_by(col<^^Wallet::balance>.asc()).all().at(0).id == 3);
      const auto sql = "SELECT SUM(balance) AS total FROM " + orm::quote_ident(db.dialect(), "Wallet");
      const auto sum = db.query(orm::unsafe_sql(sql)).rows.at(0).at(0);
      CHECK(orm::from_value<Money>(sum) == Money::parse("-79.52"));
      CHECK(db.query(orm::unsafe_sql("SELECT COUNT(*) FROM " + orm::quote_ident(db.dialect(), "Wallet") + " WHERE balance = ?"), Money::parse("9.99")).rows.at(0).at(0) == orm::Value(std::int64_t{1}));
      test::drop_tables(db, {"Wallet", "_orm_migrations"});
    }
  }
}

TEST_CASE("enum class は名前で保存し、未知の値は例外") {
  CHECK_THROWS_AS(orm::to_value(static_cast<Role>(99)), orm::Error);
  CHECK_THROWS_AS(orm::from_value<Role>(orm::Value(std::string("root"))), orm::Error);
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      create<Account>(db, backend.name);
      db.insert(Account{1, Role::admin, {}});
      db.insert(Account{2, Role::member, Role::admin});
      CHECK(db.from<Account>().where(col<^^Account::role> == Role::admin).all().at(0).id == 1);
      CHECK(db.from<Account>().where(col<^^Account::sub>.in({Role::admin})).all().at(0).sub == Role::admin);
      const auto table = orm::quote_ident(db.dialect(), "Account");
      // CHECK が効くので、生SQL でも未知の値は入らない。大文字小文字も区別する。
      for(const char* bad : {"root", "Admin"}) CHECK_THROWS_AS(db.query(orm::unsafe_sql("INSERT INTO " + table + " VALUES (3, ?, NULL)"), bad), orm::Error);
      test::drop_tables(db, {"Account", "_orm_migrations"});
    }
  }
}

TEST_CASE("enum の列挙子の追加、削除、列の rename が migration できる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::drop_tables(db, {"Item", "_orm_migrations"});
      const auto dir = test::temp(std::string("enum_") + backend.name);
      const auto step = [&](const char* name, const orm::Schema& s, bool force = false) {
        CHECK(orm::migrate::generate(dir, name, s, db.dialect(), force).has_value());
        CHECK(orm::migrate::apply(db, dir).size() == 1);
        CHECK_FALSE(orm::migrate::generate(dir, "again", s, db.dialect()).has_value());
      };
      step("a", orm::schema_of<e1::Item>());
      db.insert(e1::Item{1, e1::Kind::b});
      step("b", orm::schema_of<e2::Item>()); // 追加は destructive ではない
      db.insert(e2::Item{2, e2::Kind::c, e2::Kind::a});
      step("c", orm::schema_of<e3::Item>(), true); // other を削除
      CHECK(db.from<e3::Item>().where(col<^^e3::Item::type> == e2::Kind::c).count() == 1);
      const auto insert = "INSERT INTO " + orm::quote_ident(db.dialect(), "Item") + " VALUES (3, 'z')";
      CHECK_THROWS_AS(db.query(orm::unsafe_sql(insert)), orm::Error);
      // 列挙子の削除は destructive。使っている行があれば適用に失敗する。
      const auto narrow = orm::schema_of<e4::Item>();
      CHECK_THROWS_AS(orm::migrate::generate(dir, "d", narrow, db.dialect()), orm::Error);
      CHECK(orm::migrate::generate(dir, "d", narrow, db.dialect(), true).has_value());
      CHECK_THROWS_AS(orm::migrate::apply(db, dir), orm::Error);
      CHECK(db.from<e3::Item>().count() == 2);
      std::filesystem::remove_all(dir);
      test::drop_tables(db, {"Item", "_orm_migrations"});
    }
  }
}

TEST_CASE("chrono の 4 型: うるう日、マイクロ秒、1970 年以前が往復する") {
  const Times leap{1, sys_days{2024y / February / 29} + 23h + 59min + 59s + 999999us, local_days{2024y / February / 29} + 12h + 1us, 2024y / February / 29, 23h + 59min + 59s + 999999us, {}, {}};
  const Times old{2, sys_days{1901y / January / 2} + 3h + 100ms, local_days{1969y / December / 31} + 23h, 1000y / January / 1, 0us, sys_days{1969y / July / 20} + 20h, 1969y / July / 20};
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      create<Times>(db, backend.name);
      for(const auto& t : {leap, old}) {
        const auto r = db.insert(t);
        CHECK(r.at == t.at);
        const auto read = db.from<Times>().where(col<^^Times::id> == t.id).first();
        REQUIRE(read.has_value());
        CHECK(read->at == t.at);
        CHECK(read->local == t.local);
        CHECK(read->day == t.day);
        CHECK(read->time == t.time);
        CHECK(read->maybe_at == t.maybe_at);
        CHECK(read->maybe_day == t.maybe_day);
      }
      CHECK(db.from<Times>().where(col<^^Times::at> == leap.at && col<^^Times::local> == leap.local && col<^^Times::day> == leap.day && col<^^Times::time> == leap.time).count() == 1);
      CHECK(db.from<Times>().where(col<^^Times::at> < sys_days{1970y / January / 1}).all().at(0).id == 2);
      CHECK(db.from<Times>().order_by(col<^^Times::at>.asc()).all().at(0).id == 2);

      // session は UTC。サーバーや OS のタイムゾーンに依存しない。
      struct Now {
        sys_time<microseconds> t;
      };
      const auto now = db.query_as<Now>("SELECT CURRENT_TIMESTAMP AS t").at(0).t;
      CHECK(abs(now - floor<microseconds>(system_clock::now())) < 1min);
      test::drop_tables(db, {"Times", "_orm_migrations"});
    }
  }
}

TEST_CASE("chrono の不正な値は例外") {
  CHECK_THROWS_AS(orm::to_value(year_month_day{2023y / February / 29}), orm::Error);
  CHECK_THROWS_AS(orm::to_value(year_month_day{}), orm::Error);
  CHECK_THROWS_AS(orm::to_value(microseconds(24h)), orm::Error);
  CHECK_THROWS_AS(orm::to_value(microseconds(-1)), orm::Error);
  CHECK_THROWS_AS(orm::from_value<year_month_day>(orm::Value(std::string("2023-02-29"))), orm::Error);
  CHECK_THROWS_AS(orm::from_value<microseconds>(orm::Value(std::string("12:00:00.1234567"))), orm::Error);
  CHECK_THROWS_AS((orm::from_value<sys_time<microseconds>>(orm::Value(std::string("2024-01-01 00:00:00+09")))), orm::Error);
  CHECK(orm::from_value<sys_time<microseconds>>(orm::Value(std::string("2024-01-01 00:00:00.5+00"))) == sys_days{2024y / January / 1} + 500ms);
}
