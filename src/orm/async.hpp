// worker thread の上で DB の処理を実行する AsyncDb と、その結果を待つ Task / sync_wait。
#pragma once
#include <condition_variable>
#include <coroutine>
#include <deque>
#include <exception>
#include <mutex>
#include <optional>
#include <utility>
#include <variant>

#include "orm/db.hpp"

namespace orm {

template <class T> class Task;
template <class T> T sync_wait(Task<T> task);

namespace detail {

// sync_wait を起こす。待つ側がすぐに破棄するので、mutex を持ったまま通知する。
struct Done {
  std::mutex mutex;
  std::condition_variable ready;
  bool set = false;
  void notify() noexcept {
    std::lock_guard lock(mutex);
    set = true;
    ready.notify_one();
  }
  void wait() {
    std::unique_lock lock(mutex);
    ready.wait(lock, [&] { return set; });
  }
};

struct PromiseBase {
  std::coroutine_handle<> continuation = std::noop_coroutine();
  Done* done = nullptr; // sync_wait が待っている場合だけ
  std::exception_ptr error;

  struct Final {
    bool await_ready() const noexcept { return false; }
    template <class P> std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) const noexcept {
      PromiseBase& p = h.promise();
      if(!p.done) return p.continuation;
      p.done->notify(); // この後は frame が破棄されうる
      return std::noop_coroutine();
    }
    void await_resume() const noexcept {}
  };
  std::suspend_always initial_suspend() noexcept { return {}; }
  Final final_suspend() noexcept { return {}; }
  void unhandled_exception() noexcept { error = std::current_exception(); }
  void rethrow() const {
    if(error) std::rethrow_exception(error);
  }
};

template <class T> struct Promise : PromiseBase {
  std::optional<T> value;
  void return_value(T v) { value.emplace(std::move(v)); }
  T result() {
    rethrow();
    return std::move(*value);
  }
};
template <> struct Promise<void> : PromiseBase {
  void return_void() {}
  void result() const { rethrow(); }
};

} // namespace detail

// co_await するか sync_wait に渡すまで実行しない coroutine。どちらも 1 回だけで、frame はそこで破棄する。
// 完了を待っている coroutine は破棄しないこと (cancel は対応しない)。
template <class T> class [[nodiscard]] Task {
public:
  struct promise_type : detail::Promise<T> {
    Task get_return_object() { return Task(std::coroutine_handle<promise_type>::from_promise(*this)); }
  };

  Task(Task&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
  Task& operator=(Task&&) = delete;
  ~Task() {
    if(handle_) handle_.destroy();
  }

  auto operator co_await() && {
    struct Awaiter {
      Task task;
      bool await_ready() const noexcept { return false; }
      std::coroutine_handle<> await_suspend(std::coroutine_handle<> caller) noexcept {
        task.handle_.promise().continuation = caller;
        return task.handle_;
      }
      T await_resume() { return task.handle_.promise().result(); }
    };
    check();
    return Awaiter{std::move(*this)};
  }

private:
  friend T sync_wait<T>(Task<T>);
  explicit Task(std::coroutine_handle<promise_type> handle) : handle_(handle) {}
  void check() const {
    if(!handle_) throw Error("the task was already awaited");
  }
  std::coroutine_handle<promise_type> handle_;
};

// job を投入順に固定数の thread で実行する。破棄は、投入済みの job がすべて終わるまで待つ。
class Executor {
public:
  using Job = std::move_only_function<void()>; // 例外を投げてはならない

  explicit Executor(std::size_t threads);
  ~Executor() { shutdown(); }
  Executor(const Executor&) = delete;
  Executor& operator=(const Executor&) = delete;

  void post(Job job);
  // 呼び出し元がいずれかの Executor の thread か。
  static bool on_worker() noexcept;

private:
  // 自分の thread から破棄した場合は、その thread が Executor より後まで残るので共有する。
  struct State {
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<Job> jobs;
    bool stop = false;
  };
  static Job take(State& state);
  void shutdown() noexcept;
  std::shared_ptr<State> state_ = std::make_shared<State>();
  std::vector<std::thread> threads_;
};

// worker で呼ぶと、全 worker が待ち合って止まりうるので例外にする。
template <class T> T sync_wait(Task<T> task) {
  if(Executor::on_worker()) throw Error("sync_wait() cannot be called on a worker thread");
  task.check();
  detail::Done done;
  task.handle_.promise().done = &done;
  task.handle_.resume();
  done.wait();
  return task.handle_.promise().result();
}

namespace detail {
// 戻り値にすると、接続を返した後で使われるもの。
template <class T> inline constexpr bool is_deferred = false;
template <class T> inline constexpr bool is_deferred<Task<T>> = true;
template <class T, class... J> inline constexpr bool is_deferred<Query<T, J...>> = true;
} // namespace detail

// Pool の接続を worker thread で使う。Pool は AsyncDb より長生きさせる。
// Pool の factory は複数の thread から同時に呼ばれる。
class AsyncDb {
public:
  // acquire_timeout は worker が接続の空きを待つ上限。超えると、その処理は Error になる。
  AsyncDb(Pool& pool, std::size_t threads, std::chrono::milliseconds acquire_timeout = std::chrono::seconds(30)) : pool_(pool), timeout_(acquire_timeout), executor_(threads) {}

  // fn(Db&) を worker で実行する。接続を返してから、呼び出し元の coroutine を worker 上で再開する。
  // Db& は fn の中だけで使う。fn が参照で捕まえた変数は、Task の完了まで生かしておく。
  template <class F> auto run(F fn) {
    using R = std::remove_cvref_t<std::invoke_result_t<F&, Db&>>;
    static_assert(!detail::is_deferred<R>, "run() must not return a Task or a Query: the connection is released when the function returns");
    return submit<R>(executor_, pool_, timeout_, std::move(fn));
  }

private:
  template <class R, class F> struct Awaiter {
    Executor& executor;
    Pool& pool;
    std::chrono::milliseconds timeout;
    F& fn;
    std::optional<std::conditional_t<std::is_void_v<R>, std::monostate, R>> result{};
    std::exception_ptr error{};

    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> caller) {
      executor.post([this, caller] {
        try {
          const Pool::Handle db = pool.acquire(timeout);
          if constexpr(std::is_void_v<R>) {
            std::invoke(fn, *db);
            result.emplace();
          } else {
            result.emplace(std::invoke(fn, *db));
          }
        } catch(...) {
          error = std::current_exception();
        }
        caller.resume();
      });
    }
    R await_resume() {
      if(error) std::rethrow_exception(error);
      if constexpr(!std::is_void_v<R>) return std::move(*result);
    }
  };

  // fn は coroutine frame が持つ。AsyncDb 本体は参照しないので、実行中に移る先は Executor と Pool だけ。
  template <class R, class F> static Task<R> submit(Executor& executor, Pool& pool, std::chrono::milliseconds timeout, F fn) { co_return co_await Awaiter<R, F>{executor, pool, timeout, fn}; }

  Pool& pool_;
  std::chrono::milliseconds timeout_;
  Executor executor_; // 破棄で job を待つので、最後に置く
};

} // namespace orm
