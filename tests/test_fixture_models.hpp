// 全型・制約・index を持つモデル (T-16) 。tests/fixtures/migrations は 0.1.0 (phase 3) の generate の出力なので、
// このモデルを変えると T-21 が失敗する。
#pragma once
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "orm/schema.hpp"

namespace fx {

enum class Role { member, admin };

struct[[= orm::composite_index("name,age")]] Account {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(128) ]] std::string email;
  [[= orm::max_length(64)]] std::string name;
  [[= orm::default_sql("0")]] int age;
  bool active;
  std::int64_t big;
  double score;
  std::optional<std::string> bio;
  orm::Blob avatar;
  std::chrono::sys_time<std::chrono::microseconds> created_at;
  std::chrono::local_time<std::chrono::microseconds> local_at;
  std::chrono::year_month_day birthday;
  std::chrono::microseconds alarm;
  Role role;
  orm::Decimal<12, 2> balance;
  orm::Uuid public_id;
  std::optional<orm::Json> settings;
  [[= orm::unique]] std::optional<std::int64_t> code;
  [[= orm::references(^^Account::code, orm::OnDelete::set_null)]] std::optional<std::int64_t> invited_by;
};

struct[[= orm::composite_unique("author_id,title")]] Article {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::references(^^Account::id, orm::OnDelete::cascade), = orm::index ]] std::int64_t author_id;
  [[= orm::max_length(128)]] std::string title;
  [[= orm::default_sql("'draft'")]] std::optional<std::string> state;
};

struct Label {
  [[= orm::primary_key]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(64) ]] std::string name;
};

struct ArticleLabel {
  [[ = orm::primary_key, = orm::references(^^Article::id, orm::OnDelete::cascade) ]] std::int64_t article_id;
  [[ = orm::primary_key, = orm::references(^^Label::id, orm::OnDelete::cascade) ]] std::int64_t label_id;
};

} // namespace fx
