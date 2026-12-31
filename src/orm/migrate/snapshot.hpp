// 直前の migration 時点のスキーマを保存する snapshot。
#pragma once
#include <string>

#include "orm/schema.hpp"

namespace orm::migrate {

// 先頭の "V <版番号>" がない snapshot は版番号を導入する前のもの。形式を変えたら版を上げて旧版も読む。
inline constexpr int snapshot_version = 2;

std::string serialize(const Schema& s);
Schema parse(const std::string& text);

} // namespace orm::migrate
