#include <doctest/doctest.h>

#include "drv/postgres/placeholders.hpp"
#include "orm/core.hpp"

TEST_CASE("? は文字列とコメントの外だけ $n になる") {
  CHECK(orm::to_dollar_placeholders("a=? AND b='?' /* ? */ -- ?\n AND $$?$$ = ? ?? 'x''?'") == "a=$1 AND b='?' /* ? */ -- ?\n AND $$?$$ = $2 ? 'x''?'");
}

TEST_CASE("識別子の引用符は二重化する") {
  CHECK(orm::quote_ident(orm::Dialect::postgres, "a\"b") == "\"a\"\"b\"");
  CHECK(orm::quote_ident(orm::Dialect::mysql, "a`b") == "`a``b`");
}
