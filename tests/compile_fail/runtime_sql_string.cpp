// 実行時に作った std::string は生SQL にできない。
#include "models.hpp"

void f(orm::Db& db, const std::string& input) {
  db.query("SELECT * FROM User WHERE name = " + input);
}
