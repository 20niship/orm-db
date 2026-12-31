// join していないテーブルの列では group by できない。
#include "models.hpp"

void f(orm::Db& db) {
  db.from<User>().group_by(orm::col<^^Post::id>);
}
