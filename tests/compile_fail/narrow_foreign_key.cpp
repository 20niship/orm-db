#include "models.hpp"

// int32 の FK で int64 の id を参照すると、children() に渡したキーが切り詰められて別の行が返り得る。
struct Note {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^User::id)]] std::int32_t user_id;
};
void f(orm::Db& db, const std::vector<User>& users) {
  db.children<^^Note::user_id>(users);
}
