#include "models.hpp"

// 逆向き: int64 の FK で int32 の id を参照すると、parents() のキーが切り詰められる。
struct Small {
  [[= orm::primary_key]] std::int32_t id;
};
struct Note {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^Small::id)]] std::int64_t small_id;
};
void f(orm::Db& db, const std::vector<Note>& notes) {
  db.parents<^^Note::small_id>(notes);
}
