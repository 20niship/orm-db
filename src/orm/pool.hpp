// 接続プール。
#pragma once
#include <condition_variable>
#include <mutex>

#include "orm/db.hpp"

namespace orm {

// 固定上限の接続プール。Handle の破棄で返却し、壊れた接続は捨てる。Pool は Handle より長生きさせる。
class Pool {
public:
  using Factory = std::function<std::unique_ptr<Driver>()>;
  struct Return {
    Pool* pool;
    void operator()(Db* db) const { pool->release(db); }
  };
  using Handle = std::unique_ptr<Db, Return>;

  Pool(Factory factory, std::size_t max) : factory_(std::move(factory)), max_(max) {}

  Handle acquire();

private:
  void release(Db* raw);
  Factory factory_;
  std::size_t max_, open_ = 0;
  std::vector<std::unique_ptr<Db>> idle_;
  std::mutex mutex_;
  std::condition_variable ready_;
};

} // namespace orm
