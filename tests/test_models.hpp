#pragma once
#include <cstdint>
#include <optional>
#include <string>

#include "orm/schema.hpp"

namespace v1 {
struct User {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[= orm::unique]] std::string email;
  std::string name;
  int age;
};
struct Post {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::references(^^User::id, orm::OnDelete::cascade), = orm::index ]] std::int64_t author_id;
  std::string title;
  bool published;
  std::optional<std::string> body;
  double score;
  orm::Blob raw;
};
} // namespace v1
