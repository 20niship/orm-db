#pragma once
#include "orm/db.hpp"

struct User {
  [[= orm::primary_key]] std::int64_t id;
  std::string name;
};
struct Post {
  [[= orm::primary_key]] std::int64_t id;
};
struct Comment {
  [[= orm::primary_key]] std::int64_t id;
  [[= orm::references(^^Post::id)]] std::int64_t post_id;
};
