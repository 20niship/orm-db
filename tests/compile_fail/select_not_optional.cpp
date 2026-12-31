// 合計は NULL になりうるので optional で受ける。
#include "models.hpp"

struct Row {
  std::int64_t total;
};

void f(orm::Db& db) {
  db.from<User>().select<Row>(orm::sum(orm::col<^^User::id>).as<^^Row::total>());
}
