// join していないテーブルの列は射影できない。
#include "models.hpp"

struct Row {
  std::int64_t id;
};

void f(orm::Db& db) {
  db.from<User>().select<Row>(orm::col<^^Post::id>.as<^^Row::id>());
}
