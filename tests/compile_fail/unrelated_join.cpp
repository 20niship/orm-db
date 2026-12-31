// クエリのテーブルと関係のない FK では join できない。
#include "models.hpp"

void f(orm::Db& db) {
  db.from<User>().inner_join<^^Comment::post_id>();
}
