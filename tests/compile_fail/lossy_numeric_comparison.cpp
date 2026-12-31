// 整数の列を小数と比較すると切り捨てられるので、コンパイルエラーにする。
#include "models.hpp"

void f(orm::Db& db) {
  db.from<User>().where(orm::col<^^User::id> == 1.5);
}
