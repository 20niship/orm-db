// 別テーブルの列は where に渡せない。
#include "models.hpp"

void f(orm::Db& db) {
  db.from<User>().where(orm::col<^^Post::id> == 1);
}
