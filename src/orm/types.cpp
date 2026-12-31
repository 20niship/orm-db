#include "orm/types.hpp"

namespace orm::detail {

std::int64_t parse_scaled(std::string_view s, int scale) {
  const bool negative = s.starts_with('-');
  if(negative) s.remove_prefix(1);
  std::int64_t v = 0;
  int fraction = -1; // 小数点より後の桁数。-1 は小数点の前。
  bool any = false;
  auto push = [&](int digit) {
    if(v >= pow10(17)) throw Error("decimal overflow");
    v = v * 10 + digit;
  };
  for(char c : s) {
    if(c == '.' && fraction < 0 && any) {
      fraction = 0;
      any = false;
      continue;
    }
    if(c < '0' || c > '9') throw Error("invalid decimal");
    any = true;
    if(fraction >= scale) {
      if(c != '0') throw Error("decimal has too many fraction digits");
      continue;
    }
    push(c - '0');
    if(fraction >= 0) ++fraction;
  }
  if(!any) throw Error("invalid decimal");
  for(int i = fraction < 0 ? 0 : fraction; i < scale; ++i) push(0);
  return negative ? -v : v;
}

} // namespace orm::detail
