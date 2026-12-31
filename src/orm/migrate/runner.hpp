// migration の生成と適用。履歴テーブルで適用済みを管理する。
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "orm/db.hpp"

namespace orm::migrate {

// 差分があれば dir/NNNN_name/{up.sql, down.sql, schema.snapshot} を作り、そのパスを返す。DB 接続は不要。
std::optional<std::filesystem::path> generate(const std::filesystem::path& dir, std::string_view name, const Schema& now, Dialect d, bool allow_destructive = false);

// 未適用の migration を順に適用し、適用した名前を返す。
// SQLite/PostgreSQL は 1 migration = 1 transaction。MySQL の DDL は rollback できないので、
// 途中で失敗した migration は applied=0 で残り、手で直すまで以降を拒否する。
std::vector<std::string> apply(Db& db, const std::filesystem::path& dir);

// 最後に適用した migration を down.sql で戻し、その名前を返す。適用済みがなければ nullopt。
// データが消えうる down.sql は allow_data_loss がないと実行しない。戻るのはスキーマだけである。
std::optional<std::string> rollback(Db& db, const std::filesystem::path& dir, bool allow_data_loss = false);

// 既存の DB を管理下に置く。最初の migration を実行せず適用済みにし、その名前を返す。
// 履歴が空でない場合と、DB が最初の migration の snapshot と違う場合 (allow_drift がなければ) は例外。
// DB に足すのは履歴テーブルだけで、他のテーブルとデータは変えない。
std::string baseline(Db& db, const std::filesystem::path& dir, bool allow_drift = false);

struct Drift {
  std::vector<std::string> differences; // 最後に適用した migration の snapshot と実 DB の違い
  std::vector<std::string> warnings;    // 読み取れず、比べていない項目
};
// DB を読むだけで、何も変えない。
Drift drift(Db& db, const std::filesystem::path& dir);

namespace detail {
std::vector<std::filesystem::path> list(const std::filesystem::path& dir);
void ensure_history(Db& db);
} // namespace detail

} // namespace orm::migrate
