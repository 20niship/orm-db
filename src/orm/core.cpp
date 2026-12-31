#include "orm/core.hpp"

namespace orm {

UnsafeSql unsafe_sql(std::string text) {
  return {std::move(text)};
}

std::string quote_ident(Dialect d, std::string_view name) {
  const char q = d == Dialect::mysql ? '`' : '"';
  std::string out(1, q);
  for(char c : name) {
    if(c == '\0') throw Error("identifier contains NUL");
    out += c;
    if(c == q) out += q;
  }
  out += q;
  return out;
}

} // namespace orm
