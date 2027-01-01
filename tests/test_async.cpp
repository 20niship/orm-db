// T-26: async の例外伝播、終了時の未完了 job、pool 枯渇。CI では ThreadSanitizer でも実行する。
#include <atomic>
#include <latch>
#include <thread>

#include "orm/async.hpp"
#include "orm/schema.hpp"
#include "test_util.hpp"

using namespace std::chrono_literals;

namespace {

struct AsyncItem {
  [[ = orm::primary_key, = orm::auto_increment ]] int id = 0;
  [[= orm::unique]] std::string name;
  int hits = 0;
};

struct Boom {
  int code;
};

void reset(orm::Db& db) {
  test::drop_tables(db, {"AsyncItem"});
  const auto dialect = db.dialect();
  const char* id = dialect == orm::Dialect::sqlite ? "INTEGER PRIMARY KEY" : dialect == orm::Dialect::postgres ? "SERIAL PRIMARY KEY" : "INT AUTO_INCREMENT PRIMARY KEY";
  db.run("CREATE TABLE " + orm::quote_ident(dialect, "AsyncItem") + " (id " + id + ", name VARCHAR(100) NOT NULL UNIQUE, hits INT NOT NULL)");
}

// 呼んだ式の終わりに実行を始め、誰も待たない coroutine。破棄時に未完了の job を残すために使う。
// GCC 16 は coroutine を作る側の後処理で frame の参照数を atomic でなく書くので、suspend_never で
// すぐに始めると、worker で再開した側と data race になる。作り終えてから再開する。
struct Detached {
  std::coroutine_handle<> handle;
  ~Detached() { handle.resume(); }
  struct promise_type {
    Detached get_return_object() { return {std::coroutine_handle<promise_type>::from_promise(*this)}; }
    std::suspend_always initial_suspend() noexcept { return {}; }
    std::suspend_never final_suspend() noexcept { return {}; }
    void return_void() {}
    void unhandled_exception() { std::terminate(); }
  };
};

orm::Task<std::string> find_name(orm::AsyncDb& adb, int id) {
  co_return co_await adb.run([id](orm::Db& db) { return db.from<AsyncItem>().where(orm::col<^^AsyncItem::id> == id).first().value().name; });
}

orm::Task<std::string> add_and_find(orm::AsyncDb& adb, std::string name) {
  const int id = co_await adb.run([&](orm::Db& db) { return db.insert(AsyncItem{0, name, 0}).id; });
  co_return co_await find_name(adb, id);
}

// DB を使わないテストの接続先。
orm::Pool::Factory first_backend() {
  return test::backends().at(0).connect;
}

} // namespace

TEST_CASE("T-26: AsyncDb の結果が Task と sync_wait で返る") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db);
      orm::Pool pool(backend.connect, 2);
      orm::AsyncDb adb(pool, 2);
      CHECK(orm::sync_wait(add_and_find(adb, "a'; DROP TABLE AsyncItem; --")) == "a'; DROP TABLE AsyncItem; --");
      orm::sync_wait(adb.run([](orm::Db& conn) { conn.insert(AsyncItem{0, "void", 0}); }));
      CHECK(db.from<AsyncItem>().count() == 2);
      // move しかできない値を、fn に渡して戻り値で受け取る。
      auto owned = std::make_unique<int>(7);
      const auto back = orm::sync_wait(adb.run([owned = std::move(owned)](orm::Db&) mutable { return std::move(owned); }));
      CHECK(*back == 7);
    }
  }
}

TEST_CASE("T-26: async の例外は型を保って呼び出し側に届き、接続は Pool に戻る") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db);
      orm::Pool pool(backend.connect, 1);
      orm::AsyncDb adb(pool, 2, 2s);
      CHECK_THROWS_AS(orm::sync_wait(adb.run([](orm::Db&) { throw Boom{1}; })), Boom);
      orm::sync_wait(add_and_find(adb, "dup"));
      // 入れ子の Task を通っても同じ型になる。
      CHECK_THROWS_AS(orm::sync_wait(add_and_find(adb, "dup")), orm::UniqueViolation);
      CHECK_THROWS_AS(orm::sync_wait(find_name(adb, 999)), std::bad_optional_access);
      // transaction の中の例外は rollback する。
      CHECK_THROWS_AS(orm::sync_wait(adb.run([](orm::Db& conn) {
                        conn.transaction([&] {
                          conn.insert(AsyncItem{0, "rolled back", 0});
                          throw Boom{2};
                        });
                      })),
                      Boom);
      CHECK(orm::sync_wait(adb.run([](orm::Db& conn) { return conn.from<AsyncItem>().count(); })) == 1);
    }
  }
}

TEST_CASE("T-26: 接続の作成に失敗すると Task が例外になり、次は作り直す") {
  std::atomic<bool> fail = true;
  orm::Pool pool(
    [&, connect = first_backend()] {
      if(fail) throw orm::ConnectionError("refused");
      return connect();
    },
    1);
  orm::AsyncDb adb(pool, 2, 2s);
  CHECK_THROWS_AS(orm::sync_wait(adb.run([](orm::Db&) { return 1; })), orm::ConnectionError);
  fail = false;
  CHECK(orm::sync_wait(adb.run([](orm::Db&) { return 1; })) == 1);
}

TEST_CASE("T-26: pool が枯渇しても、多数の呼び出しは上限内の接続ですべて終わる") {
  constexpr int callers = 8, rounds = 5;
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db);
      db.insert(AsyncItem{0, "counter", 0});
      orm::Pool pool(backend.connect, 2);
      orm::AsyncDb adb(pool, 4);
      std::atomic<int> active = 0, peak = 0, failed = 0;
      {
        std::vector<std::jthread> threads;
        for(int t = 0; t < callers; ++t)
          threads.emplace_back([&] {
            for(int r = 0; r < rounds; ++r) {
              try {
                orm::sync_wait(adb.run([&](orm::Db& conn) {
                  const int now = ++active;
                  for(int seen = peak; seen < now && !peak.compare_exchange_weak(seen, now);) {
                  }
                  conn.transaction({.retries = 50}, [&] {
                    const auto item = conn.from<AsyncItem>().where(orm::col<^^AsyncItem::name> == "counter").for_update().first().value();
                    std::this_thread::sleep_for(1ms);
                    conn.from<AsyncItem>().where(orm::col<^^AsyncItem::id> == item.id).update(orm::col<^^AsyncItem::hits>.set(item.hits + 1));
                  });
                  --active;
                }));
              } catch(const orm::Error& e) {
                ++failed;
                MESSAGE(e.what());
              }
            }
          });
      }
      CHECK(failed == 0);
      CHECK(peak <= 2);
      CHECK(db.from<AsyncItem>().first().value().hits == callers * rounds);
    }
  }
}

TEST_CASE("T-26: 接続を持ったまま待っても、acquire_timeout で Error になり deadlock しない") {
  orm::Pool pool(first_backend(), 1);
  orm::AsyncDb adb(pool, 1, 50ms);
  {
    const auto held = pool.acquire();
    CHECK_THROWS_AS(orm::sync_wait(adb.run([](orm::Db&) {})), orm::Error);
  }
  orm::sync_wait(adb.run([](orm::Db&) {}));
}

TEST_CASE("T-26: coroutine は接続を返してから再開する") {
  orm::Pool pool(first_backend(), 1);
  orm::AsyncDb adb(pool, 1);
  orm::sync_wait([](orm::Pool& pool, orm::AsyncDb& adb) -> orm::Task<void> {
    co_await adb.run([](orm::Db&) {});
    const auto db = pool.acquire(50ms); // 返していなければ timeout する
  }(pool, adb));
}

TEST_CASE("T-26: worker での sync_wait は例外になる") {
  orm::Pool pool(first_backend(), 1);
  orm::AsyncDb adb(pool, 1);
  // fn の中
  CHECK_THROWS_WITH_AS(orm::sync_wait(adb.run([&](orm::Db&) { orm::sync_wait(adb.run([](orm::Db&) {})); })), "sync_wait() cannot be called on a worker thread", orm::Error);
  // 再開した coroutine の中
  CHECK_THROWS_AS(orm::sync_wait([](orm::AsyncDb& adb) -> orm::Task<void> {
                    co_await adb.run([](orm::Db&) {});
                    orm::sync_wait(adb.run([](orm::Db&) {}));
                  }(adb)),
                  orm::Error);
}

TEST_CASE("T-26: Task は 1 回しか待てず、待たなかった Task は実行せずに破棄する") {
  orm::Pool pool(first_backend(), 1);
  orm::AsyncDb adb(pool, 1);
  const auto token = std::make_shared<int>(0);
  {
    const auto unused = adb.run([token](orm::Db&) { ++*token; });
    CHECK(token.use_count() == 2);
  }
  CHECK(token.use_count() == 1);
  CHECK(*token == 0);

  auto task = adb.run([](orm::Db&) { return 1; });
  CHECK(orm::sync_wait(std::move(task)) == 1);
  CHECK_THROWS_AS(orm::sync_wait(std::move(task)), orm::Error); // NOLINT: move 後の使用を確かめる
  CHECK_THROWS_AS(static_cast<void>(std::move(task).operator co_await()), orm::Error);
  CHECK_THROWS_AS(orm::Executor(0), orm::Error);
}

TEST_CASE("T-26: AsyncDb の破棄は、未完了の job と再開後に積んだ job をすべて実行する") {
  for(const std::size_t threads : {1, 3}) {
    CAPTURE(threads);
    orm::Pool pool(first_backend(), 2);
    std::atomic<int> finished = 0, failed = 0;
    std::latch gate(1);
    {
      orm::AsyncDb adb(pool, threads);
      const auto work = [](orm::AsyncDb& adb, std::latch& gate, std::atomic<int>& finished, std::atomic<int>& failed) -> Detached {
        co_await adb.run([&](orm::Db&) { gate.wait(); });
        co_await adb.run([](orm::Db&) {}); // 破棄の途中で積む
        try {
          co_await adb.run([](orm::Db&) { throw Boom{3}; });
        } catch(const Boom&) {
          ++failed;
        }
        ++finished;
      };
      for(int i = 0; i < 10; ++i) work(adb, gate, finished, failed);
      CHECK(finished == 0);
      gate.count_down();
    }
    CHECK(finished == 10);
    CHECK(failed == 10);
  }
}

TEST_CASE("T-26: worker 自身が AsyncDb を破棄しても、止まらずに残りの job を実行する") {
  for(const std::size_t threads : {1, 3}) {
    CAPTURE(threads);
    orm::Pool pool(first_backend(), 2);
    auto adb = std::make_unique<orm::AsyncDb>(pool, threads);
    std::atomic<int> finished = 0;
    int seen = 0;
    std::latch gate(1), done(1);
    const auto destroy = [](std::unique_ptr<orm::AsyncDb>& adb, std::latch& gate, std::latch& done, std::atomic<int>& finished, int& seen) -> Detached {
      co_await adb->run([&](orm::Db&) { gate.wait(); });
      adb.reset(); // worker の上
      seen = finished;
      done.count_down();
    };
    const auto work = [](orm::AsyncDb& adb, std::atomic<int>& finished) -> Detached {
      co_await adb.run([](orm::Db&) {});
      ++finished;
    };
    destroy(adb, gate, done, finished, seen);
    for(int i = 0; i < 10; ++i) work(*adb, finished);
    gate.count_down();
    done.wait();
    CHECK(seen == 10); // 破棄が戻る前に終わっている
    CHECK(adb == nullptr);
  }
}

TEST_CASE("T-26: fn の中で AsyncDb を破棄しても止まらない") {
  orm::Pool pool(first_backend(), 2);
  auto adb = std::make_unique<orm::AsyncDb>(pool, 1);
  orm::AsyncDb& ref = *adb;
  CHECK(orm::sync_wait(ref.run([&](orm::Db&) {
          adb.reset();
          return 1;
        })) == 1);
}

TEST_CASE("T-26: 生SQL で開いた transaction は、次の利用者に引き継がない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db);
      orm::Pool pool(backend.connect, 1);
      orm::AsyncDb adb(pool, 1);
      std::vector<orm::Sql> openers{"BEGIN", "SAVEPOINT s"};
      if(db.dialect() == orm::Dialect::postgres) openers.pop_back(); // BEGIN の外では使えない
      if(db.dialect() == orm::Dialect::mysql) openers = {"BEGIN", "SET autocommit = 0"};
      for(const auto opener : openers) {
        CAPTURE(opener.text());
        db.run("DELETE FROM " + orm::quote_ident(db.dialect(), "AsyncItem"));
        // 閉じ忘れる。
        orm::sync_wait(adb.run([&](orm::Db& conn) {
          conn.query(opener);
          conn.insert(AsyncItem{0, "abandoned", 0});
        }));
        orm::sync_wait(adb.run([](orm::Db& conn) { conn.insert(AsyncItem{0, "kept", 0}); }));
        // 前の insert は rollback され、後の insert は commit されている。
        CHECK(db.from<AsyncItem>().count() == 1);
        CHECK(db.from<AsyncItem>().first().value().name == "kept");
      }
    }
  }
}
