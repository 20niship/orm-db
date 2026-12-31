// const char* でも定数でなければ生SQL にできない。
#include "models.hpp"

void f(orm::Db& db, const char* input) {
  db.query(input);
}
