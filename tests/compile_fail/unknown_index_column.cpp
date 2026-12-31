// composite_index の列名の打ち間違い。
#include "orm/schema.hpp"

struct[[= orm::composite_index("id,nmae")]] Item {
  std::int64_t id;
  std::string name;
};

void f() {
  orm::schema_of<Item>();
}
