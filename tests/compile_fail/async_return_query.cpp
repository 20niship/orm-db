// run() の外へ Query を返すと、接続を返した後で実行することになる。
#include "models.hpp"
#include "orm/async.hpp"

void f(orm::AsyncDb& adb) {
  (void)adb.run([](orm::Db& db) { return db.from<User>(); });
}
