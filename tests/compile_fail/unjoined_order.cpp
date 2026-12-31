// join していないテーブルの列では並べられない。
#include "models.hpp"

void f(orm::Db& db) {
  db.from<User>().order_by(orm::col<^^Post::id>.asc());
}
