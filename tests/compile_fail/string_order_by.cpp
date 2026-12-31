// 文字列の列名では並べられない (SQL injection の入口を作らない)。
#include "models.hpp"

void f(orm::Db& db, const std::string& input) {
  db.from<User>().order_by(input);
}
