// エラー分類、ログ、insert_many、upsert、join と集計、transaction の設定。
#include <latch>
#include <thread>
#include <utility>

#include "orm/migrate.hpp"
#include "orm/pool.hpp"
#include "test_util.hpp"

using orm::col;

namespace {

enum class Role { member, admin };

struct Author {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(64) ]] std::string email;
  std::string name;
  Role role;
};
struct Article {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::references(^^Author::id, orm::OnDelete::restrict_), = orm::index ]] std::int64_t author_id;
  std::string title;
  int likes;
};
struct Ranking {
  std::int64_t author_id;
  std::int64_t articles;
  std::optional<std::int64_t> likes;
  std::optional<double> average;
  std::optional<std::string> last_title;
};
struct Wallet {
  [[= orm::primary_key]] std::int64_t id;
  orm::Decimal<12, 2> amount;
  double ratio;
  std::chrono::year_month_day day;
};
struct Totals {
  std::optional<orm::Decimal<18, 2>> amount;
  std::optional<double> ratio;
  std::optional<std::chrono::year_month_day> first_day;
};

void reset(orm::Db& db, const std::string& label) {
  test::drop_tables(db, {"Article", "Author", "_orm_migrations"});
  const auto dir = test::temp("query_" + label);
  orm::migrate::generate(dir, "init", orm::schema_of<Article, Author>(), db.dialect());
  orm::migrate::apply(db, dir);
  std::filesystem::remove_all(dir);
}

} // namespace

TEST_CASE("一意制約と FK 違反は専用の例外になる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto a = db.insert(Author{0, "a@example.com", "a", Role::member});
      CHECK_THROWS_AS(db.insert(Author{0, "a@example.com", "dup", Role::member}), orm::UniqueViolation);
      CHECK_THROWS_AS(db.insert(Author{a.id, "b@example.com", "dup", Role::member}), orm::UniqueViolation);
      CHECK_THROWS_AS(db.insert(Article{0, a.id + 100, "x", 0}), orm::ForeignKeyViolation);
      db.insert(Article{0, a.id, "x", 0});
      CHECK_THROWS_AS(db.from<Author>().where(col<^^Author::id> == a.id).remove(), orm::ForeignKeyViolation);
    }
  }
}

TEST_CASE("on_query は SQL・行数・失敗を通知し、bind 値を含まない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      std::vector<std::string> sql;
      std::vector<std::int64_t> rows;
      int failed = 0;
      db.on_query = [&](const orm::QueryEvent& e) {
        sql.emplace_back(e.sql);
        rows.push_back(e.rows);
        failed += e.failed;
        CHECK(e.elapsed.count() >= 0);
        throw orm::Error("hook の例外は無視される");
      };
      db.insert(Author{0, "secret@example.com", "s", Role::member});
      db.from<Author>().where(col<^^Author::email> == "secret@example.com").all();
      db.from<Author>().where(col<^^Author::email> == "secret@example.com").update(col<^^Author::name>.set("t"));
      CHECK_THROWS_AS(db.insert(Author{0, "secret@example.com", "s", Role::member}), orm::UniqueViolation);
      REQUIRE(sql.size() == 4);
      for(const auto& s : sql) CHECK(s.find("secret") == std::string::npos);
      CHECK(rows[1] == 1);
      CHECK(rows[2] == 1);
      CHECK(failed == 1);
    }
  }
}

TEST_CASE("insert_many は文を分割し、1 transaction で入れる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto a = db.insert(Author{0, "a@example.com", "a", Role::member});
      // 1 行 3 個なので、この件数は 1 文の bind 上限を超える。
      const int n = static_cast<int>(db.driver().max_params() / 3) + 1000;
      std::vector<Article> rows;
      for(int i = 0; i < n; ++i) rows.push_back({0, a.id, "t", i});
      int inserts = 0, commits = 0;
      db.on_query = [&](const orm::QueryEvent& e) {
        inserts += e.sql.starts_with("INSERT");
        commits += e.sql == "COMMIT";
      };
      db.insert_many(rows);
      // SQLite は 1 行ずつ、他は 1000 行ずつ。
      CHECK(inserts == (db.dialect() == orm::Dialect::sqlite ? n : (n + 999) / 1000));
      CHECK(commits == 1);
      CHECK(db.from<Article>().count() == n);

      // id を指定する行と省く行が混ざってもよい。
      db.insert_many(std::vector<Article>{{0, a.id, "auto", 0}, {10000000, a.id, "fixed", 0}});
      CHECK(db.from<Article>().where(col<^^Article::id> == 10000000).first()->title == "fixed");

      // 後ろの分割で失敗しても、前の行は残らない。
      rows.back().author_id = a.id + 100;
      CHECK_THROWS_AS(db.insert_many(rows), orm::ForeignKeyViolation);
      CHECK(db.from<Article>().count() == n + 2);
    }
  }
}

TEST_CASE("upsert は衝突した行を更新するか、何もしない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto by_email = orm::on_conflict<^^Author::email>();
      const auto one = [&] { return db.from<Author>().where(col<^^Author::email> == "a@example.com").first().value(); };

      db.upsert(Author{0, "a@example.com", "first", Role::member}, by_email.update<^^Author::name>());
      const auto id = one().id;
      db.upsert(Author{0, "a@example.com", "second", Role::admin}, by_email.update<^^Author::name>());
      CHECK(one().id == id);
      CHECK(one().name == "second");
      CHECK(one().role == Role::member); // 指定していない列は変えない
      db.upsert(Author{0, "a@example.com", "third", Role::admin}, by_email.update<^^Author::name, ^^Author::role>());
      CHECK(one().role == Role::admin);
      db.upsert(Author{0, "a@example.com", "ignored", Role::member}, by_email.do_nothing());
      CHECK(one().name == "third");
      CHECK(db.from<Author>().count() == 1);
      // 衝突以外のエラーは無視しない。
      CHECK_THROWS_AS(db.upsert(Article{0, id + 100, "x", 0}, orm::on_conflict<^^Article::id>().do_nothing()), orm::ForeignKeyViolation);
    }
  }
}

TEST_CASE("join した別テーブルの列で絞り込み、並べる") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto a = db.insert(Author{0, "a@example.com", "a", Role::admin});
      const auto b = db.insert(Author{0, "b@example.com", "b", Role::member});
      const auto c = db.insert(Author{0, "c@example.com", "c", Role::member});
      db.insert_many(std::vector<Article>{{0, a.id, "x", 1}, {0, a.id, "y", 5}, {0, b.id, "z", 3}});

      // 親から子へ
      const auto liked = db.from<Author>().inner_join<^^Article::author_id>().where(col<^^Article::likes> > 2).order_by(col<^^Article::likes>.desc()).all();
      REQUIRE(liked.size() == 2);
      CHECK(liked[0].id == a.id);
      CHECK(liked[1].id == b.id);
      // 子から親へ。同じ名前の列 (id) があっても曖昧にならない。
      const auto by_admin = db.from<Article>().inner_join<^^Article::author_id>().where(col<^^Author::role> == Role::admin && col<^^Article::id> > 0).all();
      CHECK(by_admin.size() == 2);
      // left join は相手がない行も残す。
      CHECK(db.from<Author>().left_join<^^Article::author_id>().count() == 4);
      CHECK(db.from<Author>().inner_join<^^Article::author_id>().count() == 3);
      const auto either = db.from<Author>().left_join<^^Article::author_id>().where(col<^^Author::id> == c.id || col<^^Article::title> == "z").order_by(col<^^Author::id>.asc()).all();
      REQUIRE(either.size() == 2);
      CHECK(either[1].id == c.id);
      // join 前の条件は引き継ぐ。
      auto members = db.from<Author>();
      members.where(col<^^Author::role> == Role::member);
      CHECK(members.inner_join<^^Article::author_id>().all().size() == 1);
      CHECK(members.all().size() == 2);
    }
  }
}

TEST_CASE("group by と集計で射影する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto a = db.insert(Author{0, "a@example.com", "a", Role::member});
      const auto b = db.insert(Author{0, "b@example.com", "b", Role::member});
      const auto c = db.insert(Author{0, "c@example.com", "c", Role::member});
      db.insert_many(std::vector<Article>{{0, a.id, "x", 1}, {0, a.id, "y", 2}, {0, b.id, "z", 5}});

      const auto ranked = [&] {
        auto q = db.from<Author>().left_join<^^Article::author_id>();
        q.where(col<^^Author::role> == Role::member).group_by(col<^^Author::id>);
        return q;
      };
      const auto select = [](auto q) {
        return q.template select<Ranking>(col<^^Author::id>.as<^^Ranking::author_id>(), orm::count(col<^^Article::id>).as<^^Ranking::articles>(),
                                          orm::sum(col<^^Article::likes>).as<^^Ranking::likes>(), orm::avg(col<^^Article::likes>).as<^^Ranking::average>(),
                                          orm::max(col<^^Article::title>).as<^^Ranking::last_title>());
      };
      const auto all = select(ranked().order_by(col<^^Author::id>.asc()));
      REQUIRE(all.size() == 3);
      CHECK(all[0].articles == 2);
      CHECK(all[0].likes == 3);
      CHECK(all[0].average == 1.5);
      CHECK(all[0].last_title == "y");
      // 空の group の合計は NULL。
      CHECK(all[2].author_id == c.id);
      CHECK(all[2].articles == 0);
      CHECK_FALSE(all[2].likes.has_value());
      CHECK_FALSE(all[2].average.has_value());
      CHECK_FALSE(all[2].last_title.has_value());

      auto having = ranked().having(orm::count(col<^^Article::id>) > 0).order_by(orm::sum(col<^^Article::likes>).desc());
      const auto top = select(having);
      REQUIRE(top.size() == 2);
      CHECK(top[0].author_id == b.id);
      CHECK(having.count() == 2);
      CHECK(having.all().size() == 2);
      CHECK(ranked().having(orm::sum(col<^^Article::likes>) > 3 && orm::avg(col<^^Article::likes>) > 4.5).count() == 1);

      CHECK(db.from<Author>().select_column(orm::count()) == std::vector<std::int64_t>{3});
      CHECK(db.from<Article>().where(col<^^Article::id> < 0).select_column(orm::sum(col<^^Article::likes>)).at(0) == std::nullopt);
      CHECK(db.from<Author>().distinct().select_column(col<^^Author::role>) == std::vector{Role::member});
      auto writers = db.from<Author>().inner_join<^^Article::author_id>().distinct();
      CHECK(writers.all().size() == 2);
      CHECK(writers.count() == 2);
      CHECK_THROWS_AS(db.from<Author>().distinct().all_rows().remove(), orm::Error);
    }
  }
}

TEST_CASE("Decimal、浮動小数、日付の集計") {
  using namespace std::chrono;
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::drop_tables(db, {"Wallet", "_orm_migrations"});
      const auto dir = test::temp(std::string("wallet_") + backend.name);
      orm::migrate::generate(dir, "init", orm::schema_of<Wallet>(), db.dialect());
      orm::migrate::apply(db, dir);
      std::filesystem::remove_all(dir);
      using Money = orm::Decimal<12, 2>;
      // 合計は列の桁数 (12) を超える。
      db.insert_many(std::vector<Wallet>{{1, Money::parse("9999999999.99"), 0.5, 2024y / 2 / 29}, {2, Money::parse("9999999999.99"), 0.25, 1969y / 7 / 20}});
      const auto t =
        db.from<Wallet>()
          .select<Totals>(orm::sum(col<^^Wallet::amount>).as<^^Totals::amount>(), orm::sum(col<^^Wallet::ratio>).as<^^Totals::ratio>(), orm::min(col<^^Wallet::day>).as<^^Totals::first_day>())
          .at(0);
      CHECK(t.amount == orm::Decimal<18, 2>::parse("19999999999.98"));
      CHECK(t.ratio == 0.75);
      CHECK(t.first_day == 1969y / 7 / 20);
      CHECK(db.from<Wallet>().select_column(orm::max(col<^^Wallet::amount>)).at(0) == Money::parse("9999999999.99"));
      CHECK(db.from<Wallet>().group_by(col<^^Wallet::id>).having(orm::sum(col<^^Wallet::amount>) > orm::Decimal<18, 2>::parse("1.00")).count() == 2);
    }
  }
}

TEST_CASE("直列化失敗は retries の回数まで transaction 全体を再試行する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      int attempts = 0;
      db.transaction({.isolation = orm::Isolation::serializable, .retries = 3}, [&] {
        db.insert(Author{0, "a@example.com", "a", Role::member});
        if(++attempts < 3) throw orm::SerializationFailure("retry");
      });
      CHECK(attempts == 3);
      CHECK(db.from<Author>().count() == 1);

      attempts = 0;
      const auto always = [&] {
        db.transaction({.retries = 2}, [&] {
          ++attempts;
          db.transaction([&] { throw orm::SerializationFailure("retry"); });
        });
      };
      CHECK_THROWS_AS(always(), orm::SerializationFailure);
      CHECK(attempts == 3);
      CHECK_FALSE(db.in_transaction());
      CHECK_THROWS_AS(db.transaction([&] { db.transaction({.retries = 1}, [] {}); }), orm::Error);
      for(auto level : {orm::Isolation::read_committed, orm::Isolation::repeatable_read})
        db.transaction({.isolation = level}, [&] { db.from<Author>().where(col<^^Author::id> > 0).for_update().all(); });
    }
  }
}

TEST_CASE("deadlock した transaction は再試行で両方成功する") {
  for(const auto& backend : test::backends()) {
    // SQLite は書き込みの transaction が同時に 1 つなので deadlock しない。
    if(std::string_view(backend.name) == "sqlite") continue;
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto a = db.insert(Author{0, "a@example.com", "a", Role::member});
      const auto b = db.insert(Author{0, "b@example.com", "b", Role::member});
      std::latch locked(2);
      std::atomic<int> attempts = 0, succeeded = 0;
      const auto work = [&](std::int64_t first, std::int64_t second) {
        try {
          orm::Db conn(backend.connect());
          bool wait = true;
          conn.transaction({.retries = 3}, [&] {
            ++attempts;
            conn.from<Author>().where(col<^^Author::id> == first).for_update().first();
            if(std::exchange(wait, false)) locked.arrive_and_wait();
            conn.from<Author>().where(col<^^Author::id> == second).for_update().first();
          });
          ++succeeded;
        } catch(const orm::Error& e) {
          MESSAGE(e.what());
        }
      };
      std::thread other(work, b.id, a.id);
      work(a.id, b.id);
      other.join();
      CHECK(succeeded == 2);
      CHECK(attempts >= 3);
    }
  }
}

TEST_CASE("失敗した文を握りつぶしても COMMIT が成功したように見えない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      bool committed = true;
      try {
        db.transaction([&] {
          db.insert(Author{0, "a@example.com", "a", Role::member});
          try {
            db.insert(Author{0, "a@example.com", "dup", Role::member});
          } catch(const orm::UniqueViolation&) {
          }
        });
      } catch(const orm::Error&) {
        committed = false;
      }
      // PostgreSQL は transaction 全体が失敗し、他は失敗した文だけが取り消される。
      CHECK(committed == (db.dialect() != orm::Dialect::postgres));
      CHECK(db.from<Author>().count() == (committed ? 1 : 0));
      CHECK_FALSE(db.in_transaction());
    }
  }
}

TEST_CASE("statement timeout は長い文を中断し、Pool へ返すと解除される") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db setup(backend.connect());
      reset(setup, backend.name);
      const auto a = setup.insert(Author{0, "a@example.com", "a", Role::member});
      setup.insert_many(std::vector<Article>(2000, Article{0, a.id, "t", 1}));
      // 80 億行の直積。
      const auto slow = orm::unsafe_sql("SELECT COUNT(*) FROM " + [&] {
        const auto t = orm::quote_ident(setup.dialect(), "Article");
        return t + " x, " + t + " y, " + t + " z WHERE x.likes + y.likes + z.likes < 0";
      }());

      orm::Pool pool(backend.connect, 1);
      orm::Db* first = nullptr;
      {
        auto db = pool.acquire();
        first = db.get();
        db->set_statement_timeout(std::chrono::milliseconds(200));
        const auto start = std::chrono::steady_clock::now();
        CHECK_THROWS_AS(db->query(slow), orm::Error);
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
        CHECK(db->from<Author>().count() == 1);
        // transaction の中で中断しても、後で使える。
        CHECK_THROWS_AS(db->transaction([&] {
          db->insert(Author{0, "b@example.com", "b", Role::member});
          db->query(slow);
        }),
                        orm::Error);
        CHECK_FALSE(db->in_transaction());
        CHECK(db->from<Author>().count() == 1);
        CHECK_THROWS_AS(db->transaction([&] { db->set_statement_timeout(std::chrono::seconds(1)); }), orm::Error);
        CHECK_THROWS_AS(pool.acquire(std::chrono::milliseconds(50)), orm::Error);
      }
      auto db = pool.acquire(std::chrono::milliseconds(50));
      CHECK(db.get() == first);
      std::vector<std::string> sql;
      db->on_query = [&](const orm::QueryEvent& e) { sql.emplace_back(e.sql); };
      db->query("SELECT 1");
      CHECK(sql.size() == 1);
    }
  }
}

TEST_CASE("first() はクエリを変えず、group by のない having の count() は 3 DB で同じ") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      for(const auto* email : {"a@example.com", "b@example.com"}) db.insert(Author{0, email, "a", Role::member});
      CHECK(db.from<Author>().having(orm::count() > 1).count() == 1);
      CHECK(db.from<Author>().having(orm::count() > 2).count() == 0);

      auto q = db.from<Author>();
      const auto rename = [&](const std::string& from, const std::string& to) { db.run("ALTER TABLE " + orm::quote_ident(db.dialect(), "Author") + " RENAME COLUMN " + from + " TO " + to); };
      rename("name", "renamed");
      CHECK_THROWS_AS(q.first(), orm::Error);
      rename("renamed", "name");
      CHECK(q.all().size() == 2);
      CHECK_FALSE(q.limit(0).first().has_value());
    }
  }
}
