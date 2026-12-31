#include "orm/pool.hpp"

namespace orm {

Pool::Handle Pool::acquire() {
  std::unique_lock lock(mutex_);
  ready_.wait(lock, [&] { return !idle_.empty() || open_ < max_; });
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
  std::lock_guard lock(mutex_);
  if(db->healthy()) {
    db->on_query = nullptr;
    idle_.push_back(std::move(db));
  } else {
    --open_;
  }
  ready_.notify_one();
}

} // namespace orm
