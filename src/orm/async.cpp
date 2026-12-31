#include "orm/async.hpp"

namespace orm {

namespace {
thread_local bool worker = false;
}

Executor::Executor(std::size_t threads) {
  // 0 本だと job が実行されず、待つ側が戻らない。
  if(threads == 0) throw Error("Executor needs at least one thread");
  try {
    for(std::size_t i = 0; i < threads; ++i)
      threads_.emplace_back([state = state_] {
        worker = true;
        while(Job job = take(*state)) job();
      });
  } catch(...) {
    shutdown(); // join していない thread を破棄すると terminate する
    throw;
  }
}

void Executor::post(Job job) {
  // job が Executor を破棄しても安全なように、lock の中で通知して、以降はメンバに触れない。
  std::lock_guard lock(state_->mutex);
  state_->jobs.push_back(std::move(job));
  state_->ready.notify_one();
}

bool Executor::on_worker() noexcept {
  return worker;
}

// 停止の指示があり、job が残っていなければ空を返す。
Executor::Job Executor::take(State& state) {
  std::unique_lock lock(state.mutex);
  state.ready.wait(lock, [&] { return state.stop || !state.jobs.empty(); });
  if(state.jobs.empty()) return {};
  Job job = std::move(state.jobs.front());
  state.jobs.pop_front();
  return job;
}

void Executor::shutdown() noexcept {
  {
    std::lock_guard lock(state_->mutex);
    state_->stop = true;
  }
  state_->ready.notify_all();
  bool self = false;
  for(auto& t : threads_) {
    if(t.get_id() == std::this_thread::get_id()) { // 自分は join できない
      t.detach();
      self = true;
    } else {
      t.join();
    }
  }
  // 自分の thread から破棄した場合は、残った job を戻る前にここで実行する。
  if(self)
    while(Job job = take(*state_)) job();
}

} // namespace orm
