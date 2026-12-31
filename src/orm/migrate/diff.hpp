// スキーマの差分から SQL を生成する。
#pragma once
#include "orm/schema.hpp"

namespace orm::migrate {

struct Plan {
  std::vector<std::string> statements;
  std::vector<std::string> destructive; // データを失う、または既存データで失敗しうる変更
};

Plan diff(Schema old, const Schema& now, Dialect d);
// diff(old, now) を元に戻す差分。rename は逆向きの RENAME にする。戻せない場合は例外。
Plan down_diff(Schema old, const Schema& now, Dialect d);

} // namespace orm::migrate
