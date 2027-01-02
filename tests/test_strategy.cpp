// docs/implementation.md の「テスト」の T-1〜T-14。他のテストにある確認は繰り返さない。
#include <algorithm>
#include <atomic>
#include <latch>
#include <limits>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

#include "drv/postgres/placeholders.hpp"
#include "orm/migrate.hpp"
#include "orm/pool.hpp"
#include "test_util.hpp"

using orm::col;
using namespace std::chrono_literals;

namespace {

struct[[= orm::table("sel ect\"`? 表")]] Hostile {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::column("order"), = orm::unique, = orm::max_length(64) ]] std::string key;
  [[ = orm::column("a\"b`c?d"), = orm::index ]] int number;
  [[= orm::column("it's -- /* $$ 列")]] std::optional<std::string> note;
};
struct HostileChild {
  [[= orm::primary_key]] std::int64_t id;
  [[ = orm::column("?\"`"), = orm::references(^^Hostile::id) ]] std::int64_t parent;
};

struct Word {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(128) ]] std::string name;
  int hits;
  std::optional<int> score;
};
struct Mark {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[= orm::references(^^Word::id)]] std::int64_t word_id;
  std::string label;
};
struct Payload {
  [[= orm::primary_key]] std::int64_t id;
  std::string text;
  orm::Blob raw;
};
struct Stats {
  std::int64_t n;
  std::optional<std::int64_t> total;
  std::optional<double> mean;
  std::optional<int> low;
};

// テーブルを作り直す。
template <class... T> void reset(orm::Db& db, const std::string& label) {
  test::drop_tables(db, {"HostileChild", "sel ect\"`? 表", "Mark", "Word", "Payload", "_orm_migrations"});
  const auto dir = test::temp("strategy_" + label);
  CHECK(orm::migrate::generate(dir, "init", orm::schema_of<T...>(), db.dialect()).has_value());
  CHECK(orm::migrate::apply(db, dir).size() == 1);
  CHECK_FALSE(orm::migrate::generate(dir, "again", orm::schema_of<T...>(), db.dialect()).has_value());
  std::filesystem::remove_all(dir);
}

template <class F> std::string message_of(const F& f) {
  try {
    f();
  } catch(const orm::Error& e) {
    return e.what();
  }
  FAIL("no exception");
  return {};
}

std::string table(const orm::Db& db, const char* name) {
  return orm::quote_ident(db.dialect(), name);
}

std::vector<std::string> names(const std::vector<Word>& items) {
  std::vector<std::string> out;
  for(auto& i : items) out.push_back(i.name);
  return out;
}

const std::vector<std::string> hostile = {
  "x'; DROP TABLE \"Word\"; --", "`; DROP TABLE `Word`; --", "\\'; DELETE FROM Word; --", "' OR '1'='1", "?", "??", "$1", "$a1$", "/*", "-- ", "%s", "\\", "\"", "日本語 😀"};

} // namespace

TEST_CASE("T-1: 引用符や予約語を含む識別子で migration と CRUD ができる") {
  for(const auto d : {orm::Dialect::sqlite, orm::Dialect::postgres, orm::Dialect::mysql}) CHECK_THROWS_AS(orm::quote_ident(d, std::string_view("a\0b", 3)), orm::Error);
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset<HostileChild, Hostile>(db, std::string("t1_") + backend.name);
      const auto h = db.insert(Hostile{0, "k1", 1, std::nullopt});
      db.insert(HostileChild{1, h.id});
      db.upsert(Hostile{0, "k1", 2, "n"}, orm::on_conflict<^^Hostile::key>().update<^^Hostile::number, ^^Hostile::note>());
      const auto q = [&] { return db.from<Hostile>().where(col<^^Hostile::key> == "k1" && col<^^Hostile::number> == 2); };
      CHECK(q().first().value().note == "n");
      CHECK(q().update(col<^^Hostile::note>.set("m?")) == 1);
      CHECK(db.from<Hostile>().inner_join<^^HostileChild::parent>().where(col<^^HostileChild::parent> == h.id).order_by(col<^^Hostile::note>.asc()).count() == 1);
      CHECK(db.from<HostileChild>().inner_join<^^HostileChild::parent>().all().size() == 1);
      db.from<HostileChild>().all_rows().remove();
      CHECK(q().remove() == 1);
      test::drop_tables(db, {"HostileChild", "sel ect\"`? 表", "_orm_migrations"});
    }
  }
}

TEST_CASE("T-2: injection 文字列は値として往復する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset<Mark, Word>(db, std::string("t2_") + backend.name);
      for(const auto& s : hostile) {
        CAPTURE(s);
        const auto item = db.insert(Word{0, s, 0, {}});
        CHECK(item.name == s);
        CHECK(db.from<Word>().where(col<^^Word::name> == s).first().value().id == item.id);
        CHECK(db.from<Word>().where(col<^^Word::name>.in({s, s + "x"})).count() == 1);
        CHECK(db.from<Word>().where(col<^^Word::id> == item.id).update(col<^^Word::name>.set(s + "!" + s)) == 1);
        db.upsert(Word{0, s + "!" + s, 1, {}}, orm::on_conflict<^^Word::name>().update<^^Word::hits>());
        CHECK(db.from<Word>().where(col<^^Word::name> == s + "!" + s).first().value().hits == 1);
        CHECK(db.query(orm::unsafe_sql("SELECT name FROM " + table(db, "Word") + " WHERE name = ?"), s + "!" + s).rows.at(0).at(0) == orm::Value(s + "!" + s));
      }
      CHECK(db.from<Word>().count() == static_cast<std::int64_t>(hostile.size()));
    }
  }
}

TEST_CASE("T-3: contains / starts_with / ends_with の wildcard は字面どおり") {
  const std::vector<std::string> values = {"a%b", "axxb", "a_b", "axb", "a!b", "a\\b", "ab", "%", "_", "!", "\\", "a!%b", "b%", "_a"};
  const std::vector<std::string> needles = {"%", "_", "!", "\\", "a%", "%b", "a_", "_b", "!b", "a!", "\\b", "a\\", "!%", "ab"};
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset<Mark, Word>(db, std::string("t3_") + backend.name);
      for(const auto& v : values) db.insert(Word{0, v, 0, {}});
      for(const auto& n : needles) {
        CAPTURE(n);
        const auto check = [&](const auto& expr, auto match) {
          std::vector<std::string> expected;
          for(const auto& v : values)
            if(match(v)) expected.push_back(v);
          CHECK(names(db.from<Word>().where(expr).order_by(col<^^Word::id>.asc()).all()) == expected);
        };
        check(col<^^Word::name>.contains(n), [&](const std::string& v) { return v.contains(n); });
        check(col<^^Word::name>.starts_with(n), [&](const std::string& v) { return v.starts_with(n); });
        check(col<^^Word::name>.ends_with(n), [&](const std::string& v) { return v.ends_with(n); });
      }
    }
  }
}

TEST_CASE("T-4: NUL と不正な UTF-8 は例外か完全な往復で、Blob は全 byte が往復する") {
  const std::string nul("a\0b", 3), invalid = "a\xff\xfe"
                                              "b";
  orm::Blob all;
  for(int i = 0; i < 256; ++i) all.push_back(static_cast<std::byte>(i));
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset<Payload>(db, std::string("t4_") + backend.name);
      const auto read = [&](std::int64_t id) { return db.from<Payload>().where(col<^^Payload::id> == id).first().value(); };
      db.insert(Payload{1, "", all});
      CHECK(read(1).raw == all);
      const auto d = db.dialect();
      // SQLite はそのまま保存し、PostgreSQL は両方、MySQL は不正な UTF-8 を拒否する。
      if(d == orm::Dialect::postgres) {
        CHECK_THROWS_AS(db.insert(Payload{2, nul, {}}), orm::Error);
      } else {
        db.insert(Payload{2, nul, {}});
        CHECK(read(2).text == nul);
      }
      if(d == orm::Dialect::sqlite) {
        db.insert(Payload{3, invalid, {}});
        CHECK(read(3).text == invalid);
      } else {
        CHECK_THROWS_AS(db.insert(Payload{3, invalid, {}}), orm::Error);
      }
      CHECK(db.from<Payload>().count() == (d == orm::Dialect::sqlite ? 3 : d == orm::Dialect::mysql ? 2 : 1));
    }
  }
}

TEST_CASE("T-5: ? の変換は PostgreSQL の字句規則に従う") {
  const std::pair<const char*, const char*> cases[] = {
    {"'?' ?", "'?' $1"},
    {"\"?\"\"?\" ?", "\"?\"\"?\" $1"},
    {"/* ? /* ? */ ? */ ?", "/* ? /* ? */ ? */ $1"},
    {"/* /* /* */ */ ? */ ?", "/* /* /* */ */ ? */ $1"},
    {"/*/ ? */ ?", "/*/ ? */ $1"},
    {"$a1$?$a1$ ?", "$a1$?$a1$ $1"},
    {"$_2x$ $a$ ? $_2x$ ?", "$_2x$ $a$ ? $_2x$ $1"},
    {"$タグ$?$タグ$ ?", "$タグ$?$タグ$ $1"},
    {"$1$?", "$1$$1"},
    {"a$b$ ?", "a$b$ $1"},
    {"E'a\\'?' ?", "E'a\\'?' $1"},
    {"e'\\\\' ?", "e'\\\\' $1"},
    {"LIKE'a\\' ?", "LIKE'a\\' $1"},
    {"-- ?\r?", "-- ?\r$1"},
    {"'?", "'?"},
    {"\"?", "\"?"},
    {"/* ?", "/* ?"},
    {"/* /* */ ?", "/* /* */ ?"},
    {"-- ?", "-- ?"},
    {"$x$ ?", "$x$ ?"},
    {"E'\\", "E'\\"},
    {"?? ???", "? ?$1"},
  };
  for(const auto& [in, out] : cases) CHECK(orm::to_dollar_placeholders(in) == out);
  for(const auto& backend : test::backends()) {
    if(std::string_view(backend.name) != "postgres") continue;
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      const auto rows = db.query(orm::unsafe_sql("SELECT /* /* ? */ ? */ $a1$?$a1$, ?"), "v").rows;
      CHECK(rows.at(0) == std::vector<orm::Value>{std::string("?"), std::string("v")});
    }
  }
}

TEST_CASE("T-6: 生SQL の 2 文目は実行されない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset<Mark, Word>(db, std::string("t6_") + backend.name);
      db.insert(Word{0, "a", 0, {}});
      const auto del = "DELETE FROM " + table(db, "Word");
      CHECK_THROWS_AS(db.query(orm::unsafe_sql("SELECT 1; " + del)), orm::Error);
      CHECK_THROWS_AS(db.query(orm::unsafe_sql("SELECT ?; " + del), 1), orm::Error);
      CHECK_THROWS_AS(db.query(orm::unsafe_sql(del + " WHERE 1 = 0; " + del)), orm::Error);
      CHECK(db.from<Word>().count() == 1);
    }
  }
}

TEST_CASE("T-7: 例外文と on_query に bind 値と接続パスワードが含まれない") {
  const std::string secret = "s3cretValue";
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset<Mark, Word>(db, std::string("t7_") + backend.name);
      std::vector<std::string> log;
      db.on_query = [&](const orm::QueryEvent& e) { log.emplace_back(e.sql); };
      db.insert(Word{0, secret, 0, {}});
      const auto unique = message_of([&] { db.insert(Word{0, secret, 0, {}}); });
      CHECK_FALSE(unique.contains(secret));
      if(db.dialect() == orm::Dialect::mysql) CHECK(unique.contains("uq_Word_name"));
      CHECK_FALSE(message_of([&] { db.insert(Mark{0, 1000, secret}); }).contains(secret));
      if(db.dialect() != orm::Dialect::sqlite) { // SQLite は型が違っても保存する
        const auto insert = orm::unsafe_sql("INSERT INTO " + table(db, "Word") + " (name, hits) VALUES (?, ?)");
        CHECK_FALSE(message_of([&] { db.query(insert, "b", secret); }).contains(secret));
      }
      for(const auto& sql : log) CHECK_FALSE(sql.contains(secret));
    }
  }
#ifdef ORM_WITH_POSTGRES
  if(const auto url = test::env("ORM_TEST_PG"); !url.empty()) {
    for(const auto& bad : {url + " password=" + secret + " dbname=orm_no_such_db", url + " password=a " + secret, "postgresql://u:" + secret + "@[::1/db"}) {
      const auto message = message_of([&] { orm::postgres(bad); });
      CHECK_FALSE(message.contains(secret));
    }
  }
#endif
#ifdef ORM_WITH_MYSQL
  if(!test::env("ORM_TEST_MYSQL_HOST").empty() || !test::env("ORM_TEST_MYSQL_SOCKET").empty()) {
    const orm::MysqlConfig config{.host = test::env("ORM_TEST_MYSQL_HOST", "localhost"),
                                  .user = "orm_no_such_user",
                                  .password = secret,
                                  .database = "orm_test",
                                  .port = static_cast<unsigned>(std::stoul(test::env("ORM_TEST_MYSQL_PORT", "3306"))),
                                  .unix_socket = test::env("ORM_TEST_MYSQL_SOCKET"),
                                  .ssl_ca = {}};
    CHECK_FALSE(message_of([&] { orm::mysql(config); }).contains(secret));
  }
#endif
}

TEST_CASE("T-10: INT_MAX を超える長さと、切り詰められる SQL は例外") {
  constexpr auto max = static_cast<std::size_t>(std::numeric_limits<int>::max());
  CHECK(orm::detail::int_length(max) == std::numeric_limits<int>::max());
  CHECK_THROWS_AS(orm::detail::int_length(max + 1), orm::Error);
  CHECK_THROWS_AS(orm::detail::int_length(max * 2 + 3), orm::Error); // 下位 32 bit は 1
  for(const auto& backend : test::backends()) {
    if(std::string_view(backend.name) == "mysql") continue; // 長さは unsigned long で渡し、NUL の後ろも送る
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      CHECK_THROWS_WITH_AS(db.query(orm::unsafe_sql(std::string("SELECT 1\0 WHERE 1 = 0", 21))), doctest::Contains("NUL"), orm::Error);
    }
  }
}

TEST_CASE("T-11: 代表的なクエリの SQL が方言ごとの期待値と一致する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset<Mark, Word>(db, std::string("t11_") + backend.name);
      const auto d = db.dialect();
      const bool my = d == orm::Dialect::mysql, pg = d == orm::Dialect::postgres;
      const auto q = [&](std::string s) {
        if(my) std::ranges::replace(s, '"', '`');
        return s;
      };
      std::string last;
      db.on_query = [&](const orm::QueryEvent& e) { last = e.sql; };

      db.from<Word>().left_join<^^Mark::word_id>().where(col<^^Mark::label> == "x" && col<^^Word::hits> > 1).order_by(col<^^Word::id>.asc()).all();
      CHECK(last == q(R"(SELECT "Word"."id", "Word"."name", "Word"."hits", "Word"."score" FROM "Word" LEFT JOIN "Mark" ON "Mark"."word_id" = "Word"."id" )"
                      R"(WHERE ("Mark"."label" = ? AND "Word"."hits" > ?) ORDER BY "Word"."id" ASC)"));

      db.from<Word>()
        .inner_join<^^Mark::word_id>()
        .group_by(col<^^Word::id>)
        .having(orm::count() > 1)
        .order_by(orm::sum(col<^^Word::hits>).desc())
        .select<Stats>(orm::count().as<^^Stats::n>(), orm::sum(col<^^Word::hits>).as<^^Stats::total>(), orm::avg(col<^^Word::hits>).as<^^Stats::mean>(),
                       orm::min(col<^^Word::score>).as<^^Stats::low>());
      CHECK(last == q(R"(SELECT COUNT(*), SUM("Word"."hits"), AVG("Word"."hits" + 0e0), MIN("Word"."score") FROM "Word" INNER JOIN "Mark" ON "Mark"."word_id" = "Word"."id" )"
                      R"(GROUP BY "Word"."id" HAVING COUNT(*) > ? ORDER BY SUM("Word"."hits") DESC)") +
                      (pg ? " NULLS LAST" : ""));

      db.upsert(Word{0, "a", 1, {}}, orm::on_conflict<^^Word::name>().update<^^Word::hits>());
      const std::string tail = !my                              ? q(R"( ON CONFLICT ("name") DO UPDATE SET "hits" = excluded."hits")")
                               : db.driver().upsert_row_alias() ? " AS `orm_new` ON DUPLICATE KEY UPDATE `hits` = `orm_new`.`hits`"
                                                                : " ON DUPLICATE KEY UPDATE `hits` = VALUES(`hits`)";
      CHECK(last == q(R"(INSERT INTO "Word" ("name", "hits", "score") VALUES (?, ?, ?))") + tail);

      const std::string select = q(R"(SELECT "Word"."id", "Word"."name", "Word"."hits", "Word"."score" FROM "Word" ORDER BY "Word"."score" ASC)") + (pg ? " NULLS FIRST" : "");
      db.from<Word>().order_by(col<^^Word::score>.asc()).limit(2).offset(1).all();
      CHECK(last == select + " LIMIT 2 OFFSET ?");
      db.from<Word>().order_by(col<^^Word::score>.asc()).offset(1).all();
      CHECK(last == select + (pg ? " OFFSET ?" : my ? " LIMIT 18446744073709551615 OFFSET ?" : " LIMIT -1 OFFSET ?"));
    }
  }
}

TEST_CASE("T-12: NULL の並び、空集合の集計、limit / offset は DB で変わらない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset<Mark, Word>(db, std::string("t12_") + backend.name);
      const auto empty = db.from<Word>()
                           .select<Stats>(orm::count().as<^^Stats::n>(), orm::sum(col<^^Word::hits>).as<^^Stats::total>(), orm::avg(col<^^Word::hits>).as<^^Stats::mean>(),
                                          orm::min(col<^^Word::score>).as<^^Stats::low>())
                           .at(0);
      CHECK(empty.n == 0);
      CHECK_FALSE(empty.total.has_value());
      CHECK_FALSE(empty.mean.has_value());
      CHECK_FALSE(empty.low.has_value());

      db.insert(Word{0, "two", 0, 2});
      db.insert(Word{0, "null", 0, std::nullopt});
      db.insert(Word{0, "one", 0, 1});
      const auto ordered = [&](const auto& order) { return names(db.from<Word>().order_by(order).all()); };
      CHECK(ordered(col<^^Word::score>.asc()) == std::vector<std::string>{"null", "one", "two"});
      CHECK(ordered(col<^^Word::score>.desc()) == std::vector<std::string>{"two", "one", "null"});

      // left join で相手がない行は、NOT NULL の列でも NULL として並ぶ。
      db.insert(Mark{0, 1, "b"});
      db.insert(Mark{0, 3, "a"});
      const auto joined = [&](const auto& order) { return names(db.from<Word>().left_join<^^Mark::word_id>().order_by(order).all()); };
      CHECK(joined(col<^^Mark::label>.asc()) == std::vector<std::string>{"null", "one", "two"});
      CHECK(joined(col<^^Mark::label>.desc()) == std::vector<std::string>{"two", "one", "null"});

      const auto page = [&](std::int64_t limit, std::int64_t offset) { return names(db.from<Word>().order_by(col<^^Word::id>.asc()).limit(limit).offset(offset).all()); };
      CHECK(page(0, 0).empty());
      CHECK(page(2, 2) == std::vector<std::string>{"one"});
      CHECK(page(2, 3).empty());

      // 大文字小文字の扱いは揃えていない。現在の違いを固定する。
      CHECK(db.from<Word>().where(col<^^Word::name> == "TWO").count() == (db.dialect() == orm::Dialect::mysql ? 1 : 0));
      CHECK(db.from<Word>().where(col<^^Word::name>.contains("TW")).count() == (db.dialect() == orm::Dialect::postgres ? 0 : 1));
    }
  }
}

TEST_CASE("T-13: 同時 upsert と行 lock で更新が失われず、Pool は上限を超えない") {
  constexpr int threads = 8, rounds = 5;
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset<Mark, Word>(db, std::string("t13_") + backend.name);
      db.insert(Word{0, "counter", 0, {}});
      orm::Pool pool(backend.connect, 3);
      std::atomic<int> active = 0, peak = 0, failed = 0;
      std::mutex mutex;
      std::set<orm::Db*> connections;
      std::vector<std::thread> workers;
      for(int t = 0; t < threads; ++t)
        workers.emplace_back([&] {
          try {
            for(int r = 0; r < rounds; ++r) {
              auto conn = pool.acquire();
              const int now = ++active;
              for(int seen = peak; seen < now && !peak.compare_exchange_weak(seen, now);) {
              }
              {
                std::lock_guard lock(mutex);
                connections.insert(conn.get());
              }
              // MySQL は同時の upsert が deadlock になりうる。
              conn->transaction({.retries = 50}, [&] { conn->upsert(Word{0, "same", 0, {}}, orm::on_conflict<^^Word::name>().update<^^Word::hits>()); });
              conn->transaction({.retries = 50}, [&] {
                const auto item = conn->from<Word>().where(col<^^Word::name> == "counter").for_update().first().value();
                std::this_thread::sleep_for(1ms);
                conn->from<Word>().where(col<^^Word::id> == item.id).update(col<^^Word::hits>.set(item.hits + 1));
              });
              --active;
            }
          } catch(const orm::Error& e) {
            ++failed;
            MESSAGE(e.what());
          }
        });
      for(auto& w : workers) w.join();
      CHECK(failed == 0);
      CHECK(peak <= 3);
      CHECK(connections.size() <= 3);
      CHECK(db.from<Word>().count() == 2);
      CHECK(db.from<Word>().where(col<^^Word::name> == "counter").first().value().hits == threads * rounds);
    }
  }
}

TEST_CASE("T-13: serializable で競合した transaction は再試行で両方成功する") {
  for(const auto& backend : test::backends()) {
    // SQLite は書き込みの transaction が同時に 1 つなので競合しない。
    if(std::string_view(backend.name) == "sqlite") continue;
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset<Mark, Word>(db, std::string("t13s_") + backend.name);
      std::latch read(2);
      std::atomic<int> attempts = 0, succeeded = 0;
      const auto work = [&](const std::string& name) {
        try {
          orm::Db conn(backend.connect());
          bool wait = true;
          conn.transaction({.isolation = orm::Isolation::serializable, .retries = 5}, [&] {
            ++attempts;
            const auto n = conn.from<Word>().count();
            if(std::exchange(wait, false)) read.arrive_and_wait();
            conn.insert(Word{0, name, static_cast<int>(n), {}});
          });
          ++succeeded;
        } catch(const orm::Error& e) {
          MESSAGE(e.what());
        }
      };
      std::thread other(work, "b");
      work("a");
      other.join();
      CHECK(succeeded == 2);
      CHECK(attempts >= 3);
      // 直列に実行した結果と同じになる。
      CHECK(db.from<Word>().order_by(col<^^Word::hits>.asc()).all().at(1).hits == 1);
    }
  }
}

TEST_CASE("T-14: 切られた接続は ConnectionError になり、Pool は再利用しない") {
  for(const auto& backend : test::backends()) {
    if(std::string_view(backend.name) == "sqlite") continue;
    SUBCASE(backend.name) {
      orm::Db admin(backend.connect());
      const bool pg = admin.dialect() == orm::Dialect::postgres;
      orm::Pool pool(backend.connect, 1);
      const auto id_of = [&](orm::Db& db) { return std::get<std::int64_t>(db.query(orm::unsafe_sql(pg ? "SELECT pg_backend_pid()" : "SELECT CONNECTION_ID()")).rows.at(0).at(0)); };
      const auto kill = [&](std::int64_t id) {
        admin.query(orm::unsafe_sql((pg ? "SELECT pg_terminate_backend(" + std::to_string(id) + ", 5000)" : "KILL " + std::to_string(id))));
        std::this_thread::sleep_for(200ms);
      };
      // 文の種類: bind なし、bind あり (MySQL は prepared statement)、transaction の中。
      for(const int kind : {0, 1, 2}) {
        CAPTURE(kind);
        std::int64_t id = 0;
        {
          auto db = pool.acquire(1s);
          id = id_of(*db);
          if(kind == 2) {
            CHECK_THROWS_AS(db->transaction([&] {
              kill(id);
              db->query("SELECT 1");
            }),
                            orm::ConnectionError);
          } else {
            kill(id);
            if(kind == 0)
              CHECK_THROWS_AS(db->query("SELECT 1"), orm::ConnectionError);
            else
              CHECK_THROWS_AS(db->query(orm::unsafe_sql("SELECT ?"), "a"), orm::ConnectionError);
          }
          CHECK_FALSE(db->healthy());
        }
        auto db = pool.acquire(1s);
        CHECK(id_of(*db) != id);
      }
    }
  }
}
