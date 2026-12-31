#include "orm/core.hpp"

namespace orm {

UnsafeSql unsafe_sql(std::string text) {
  return {std::move(text)};
}

std::string to_string(Scaled v) {
  std::string s = std::to_string(v.value < 0 ? -v.value : v.value);
  if(v.scale > 0) {
    if(s.size() <= static_cast<std::size_t>(v.scale)) s.insert(0, v.scale + 1 - s.size(), '0');
    s.insert(s.size() - v.scale, 1, '.');
  }
  return v.value < 0 ? "-" + s : s;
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
