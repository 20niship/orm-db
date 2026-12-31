#include "orm/pool.hpp"

namespace orm {

Pool::Handle Pool::acquire() {
  std::unique_lock lock(mutex_);
  ready_.wait(lock, [&] { return !idle_.empty() || open_ < max_; });
  return take(std::move(lock));
}

Pool::Handle Pool::acquire(std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex_);
  if(!ready_.wait_for(lock, timeout, [&] { return !idle_.empty() || open_ < max_; })) throw Error("pool: timed out waiting for a connection");
  return take(std::move(lock));
}

Pool::Handle Pool::take(std::unique_lock<std::mutex> lock) {
  if(!idle_.empty()) {
    auto db = std::move(idle_.back());
    idle_.pop_back();
    return Handle(db.release(), Return{this});
  }
  ++open_;
  lock.unlock();
  try {
    return Handle(new Db(factory_()), Return{this});
  } catch(...) {
    lock.lock();
    --open_;
    ready_.notify_one();
    throw;
  }
}

void Pool::release(Db* raw) {
  std::unique_ptr<Db> db(raw);
  db->on_query = nullptr;
  bool reusable = db->healthy();
  if(reusable && db->timeout_.count() != 0) {
    // 次の利用者に timeout を引き継がない。
    try {
      db->set_statement_timeout(std::chrono::milliseconds(0));
    } catch(const Error&) {
      reusable = false;
    }
  }
  if(!reusable) db.reset(); // 空きを知らせる前に閉じて、開いたままの transaction の lock を外す
  std::lock_guard lock(mutex_);
  if(reusable) {
    idle_.push_back(std::move(db));
  } else {
    --open_;
  }
  ready_.notify_one();
}

} // namespace orm
