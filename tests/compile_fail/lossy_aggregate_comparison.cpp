// 集計の結果も、値が変わる型とは比較できない。
#include "models.hpp"

void f(orm::Db& db) {
  db.from<User>().having(orm::count() > 1.5);
}
