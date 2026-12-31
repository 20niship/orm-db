// 標準ライブラリにない列の型。
#pragma once
#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

#include "orm/core.hpp"

namespace orm {

namespace detail {
consteval std::int64_t pow10(int n) {
  std::int64_t v = 1;
  while(n--) v *= 10;
  return v;
}
// "-12.3" を 10^scale 倍の整数にする。scale より細かい端数 (0 以外) と 10^18 以上は例外。
std::int64_t parse_scaled(std::string_view s, int scale);
} // namespace detail

// 全体 P 桁 (18 以下)、小数部 S 桁の固定小数点数。int64 に 10^S 倍で持ち、double を経由しない。
template <int P, int S> class Decimal {
  static_assert(P >= 1 && P <= 18 && S >= 0 && S <= P, "Decimal<P,S> needs 1 <= P <= 18 and 0 <= S <= P");

public:
  static constexpr int precision = P, scale = S;

  Decimal() = default;
  static Decimal from_raw(std::int64_t raw) {
    constexpr std::int64_t limit = detail::pow10(P);
    if(raw <= -limit || raw >= limit) throw Error("decimal overflow");
    Decimal d;
    d.raw_ = raw;
    return d;
  }
  static Decimal parse(std::string_view s) { return from_raw(detail::parse_scaled(s, S)); }

  std::int64_t raw() const { return raw_; }
  std::string str() const { return to_string(Scaled{raw_, S}); }

  friend auto operator<=>(const Decimal&, const Decimal&) = default;
  // 絶対値は 10^18 未満なので int64 はあふれない。P 桁を超えれば from_raw が例外にする。
  friend Decimal operator+(Decimal a, Decimal b) { return from_raw(a.raw_ + b.raw_); }
  friend Decimal operator-(Decimal a, Decimal b) { return from_raw(a.raw_ - b.raw_); }

private:
  std::int64_t raw_ = 0;
};

} // namespace orm
