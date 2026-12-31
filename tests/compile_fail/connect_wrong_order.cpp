// connect の引数は中間テーブルの FK の参照先の型でなければならない。
#include "models.hpp"

void f(orm::Db& db) {
  db.connect<^^Like::user_id, ^^Like::post_id>(Post{}, User{});
}
