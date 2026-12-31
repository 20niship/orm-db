// Row の全メンバに式が必要。
#include "models.hpp"

struct Row {
  std::int64_t id;
  std::string name;
};

void f(orm::Db& db) {
  db.from<User>().select<Row>(orm::col<^^User::id>.as<^^Row::id>());
}
