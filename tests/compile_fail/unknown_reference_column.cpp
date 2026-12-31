#include "orm/db.hpp"

struct Parent;
struct Child {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^Parent, "uid")]] std::int64_t parent_id;
};
struct Parent {
  [[= orm::primary_key]] std::int64_t id;
};
orm::Schema f() {
  return orm::schema_of<Child>();
}
