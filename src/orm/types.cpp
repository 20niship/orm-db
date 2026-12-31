#include "orm/types.hpp"

#include <chrono>
#include <random>

namespace orm {

Uuid Uuid::parse(std::string_view s) {
  const auto hex = [](char c) {
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    throw Error("invalid uuid");
  };
  if(s.size() != 36) throw Error("invalid uuid");
  Uuid u;
  std::size_t at = 0;
  for(std::size_t i = 0; i < u.bytes.size(); ++i) {
    if(i == 4 || i == 6 || i == 8 || i == 10) {
      if(s[at++] != '-') throw Error("invalid uuid");
    }
    const int high = hex(s[at++]);
    u.bytes[i] = static_cast<std::uint8_t>(high * 16 + hex(s[at++]));
  }
  return u;
}

Uuid Uuid::v7() {
  std::random_device random;
  Uuid u;
  const auto ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  for(int i = 0; i < 6; ++i) u.bytes[i] = static_cast<std::uint8_t>(ms >> (8 * (5 - i)));
  for(int i = 6; i < 16; ++i) u.bytes[i] = static_cast<std::uint8_t>(random());
  u.bytes[6] = static_cast<std::uint8_t>(0x70 | (u.bytes[6] & 0x0f)); // version 7
  u.bytes[8] = static_cast<std::uint8_t>(0x80 | (u.bytes[8] & 0x3f)); // variant
  return u;
}

std::string Uuid::str() const {
  constexpr std::string_view digits = "0123456789abcdef";
  std::string out;
  for(std::size_t i = 0; i < bytes.size(); ++i) {
    if(i == 4 || i == 6 || i == 8 || i == 10) out += '-';
    out += digits[bytes[i] >> 4];
    out += digits[bytes[i] & 0x0f];
  }
  return out;
}

} // namespace orm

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
