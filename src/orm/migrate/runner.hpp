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

namespace detail {
std::vector<std::filesystem::path> list(const std::filesystem::path& dir);
void ensure_history(Db& db);
} // namespace detail

} // namespace orm::migrate
