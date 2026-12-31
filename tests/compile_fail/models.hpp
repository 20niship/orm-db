#pragma once
#include "orm/db.hpp"

struct User {
  [[= orm::primary_key]] std::int64_t id;
  std::string name;
};
struct Post {
  [[= orm::primary_key]] std::int64_t id;
};
