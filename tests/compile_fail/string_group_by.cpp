// 文字列の列名では group by できない。
#include "models.hpp"

void f(orm::Db& db, const std::string& input) {
  db.from<User>().group_by(input);
}
