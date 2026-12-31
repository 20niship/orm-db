// 整数の列は文字列と比較できない。
#include "models.hpp"

void f(orm::Db& db) {
  db.from<User>().where(orm::col<^^User::id> == "1");
}
