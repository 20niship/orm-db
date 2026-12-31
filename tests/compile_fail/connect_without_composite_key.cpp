// 2 つの FK が複合主キーでない中間テーブルは使えない (重複を防げないため)。
#include "models.hpp"

void f(orm::Db& db) {
  db.connect<^^Vote::user_id, ^^Vote::post_id>(User{}, Post{});
}
