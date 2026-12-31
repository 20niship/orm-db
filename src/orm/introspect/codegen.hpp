// pull の出力 (C++ の struct) と、drift の比較。
#pragma once
#include <string>
#include <vector>

#include "orm/introspect/catalog.hpp"

namespace orm::introspect {

// DB の名前は文字列リテラルとして escape し、C++ の名前にできないものは書き換える。
// 出力は ASCII だけになる。表せない項目は warnings に足して省く。
std::string header(const Schema& schema, Dialect d, std::vector<std::string>& warnings);

// snapshot (expected) と実 DB (actual) の違い。DB 上の表現 (列の型、DEFAULT、CHECK、key) で比べる。
std::vector<std::string> compare(const Schema& expected, const Schema& actual, Dialect d);

} // namespace orm::introspect
