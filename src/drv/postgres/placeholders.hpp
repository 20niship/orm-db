// `?` を PostgreSQL の `$n` に置き換える。文字列・識別子・コメント内は触らない。`??` は `?` そのもの。
#pragma once
#include <string>
#include <string_view>

namespace orm {

std::string to_dollar_placeholders(std::string_view s);

} // namespace orm
