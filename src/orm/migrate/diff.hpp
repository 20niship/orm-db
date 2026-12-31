// スキーマの差分から SQL を生成する。
#pragma once
#include "orm/schema.hpp"

namespace orm::migrate {

struct Plan {
  std::vector<std::string> statements;
  std::vector<std::string> destructive; // データを失う、または既存データで失敗しうる変更
};

Plan diff(Schema old, const Schema& now, Dialect d);

} // namespace orm::migrate
