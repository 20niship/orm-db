// 実 DB の読み取り。client library に依存しないので常にビルドする。
#pragma once
#include "orm/introspect/catalog.hpp"

namespace orm::introspect {

Report read_postgres(Db& db);

} // namespace orm::introspect
