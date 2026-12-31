// job を worker thread で実行する Executor。
#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "orm/error.hpp"

namespace orm {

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

} // namespace orm
