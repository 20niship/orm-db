// C++ の型と Value の変換。独自の型は Codec<T> を特殊化して追加する。
#pragma once
#include <chrono>
#include <concepts>
#include <limits>
#include <meta>
#include <optional>
#include <type_traits>

#include "orm/types.hpp"

namespace orm {

// 列の型。snapshot に数値で保存するので、追加は末尾にする。
enum class Type { boolean, int32, int64, real, text, blob, timestamptz, timestamp, date, time, enumeration, decimal, uuid, json };

// 特殊化には type (列の型)、encode、decode を定義する。NULL (std::optional) は Codec の外で扱う。
template <class T> struct Codec {
  static_assert(false, "unsupported column type (specialize orm::Codec<T>)");
};

namespace detail {
[[noreturn]] inline void type_mismatch() {
  throw Error("column type mismatch (or unexpected NULL)");
}
inline const std::string& text_of(const Value& v) {
  if(auto* p = std::get_if<std::string>(&v)) return *p;
  type_mismatch();
}

// "YYYY-MM-DD HH:MM:SS[.ffffff]"。端数が 0 なら省くので、文字列の順序と時刻の順序が一致する
// (SQLite の CURRENT_TIMESTAMP とも同じ形になる)。zone が false なら UTC の印 (+00, Z) を受け付けない。
std::string format_date(std::chrono::year_month_day d);
std::string format_time(std::chrono::microseconds t);
std::string format_datetime(std::chrono::microseconds since_epoch);
std::chrono::year_month_day parse_date(std::string_view s);
std::chrono::microseconds parse_time(std::string_view s);
std::chrono::microseconds parse_datetime(std::string_view s, bool zone);
} // namespace detail

template <class T>
  requires std::integral<T>
struct Codec<T> {
  // 符号なし整数は bind できるが、列の型にはできない (table_of で弾く)。
  static constexpr Type type = std::same_as<T, bool> ? Type::boolean : sizeof(T) <= 4 ? Type::int32 : Type::int64;
  static Value encode(T v) { return static_cast<std::int64_t>(v); }
  static T decode(const Value& v) {
    if(auto* i = std::get_if<std::int64_t>(&v)) {
      if constexpr(!std::same_as<T, bool>)
        if(*i < std::numeric_limits<T>::min() || *i > std::numeric_limits<T>::max()) throw Error("integer column out of range");
      return static_cast<T>(*i);
    }
    detail::type_mismatch();
  }
};

template <class T>
  requires std::floating_point<T>
struct Codec<T> {
  static constexpr Type type = Type::real;
  static Value encode(T v) { return static_cast<double>(v); }
  static T decode(const Value& v) {
    if(auto* d = std::get_if<double>(&v)) return static_cast<T>(*d);
    if(auto* i = std::get_if<std::int64_t>(&v)) return static_cast<T>(*i);
    detail::type_mismatch();
  }
};

template <> struct Codec<std::string> {
  static constexpr Type type = Type::text;
  static Value encode(const std::string& v) { return v; }
  static std::string decode(const Value& v) {
    if(auto* p = std::get_if<std::string>(&v)) return *p;
    detail::type_mismatch();
  }
};

template <> struct Codec<Blob> {
  static constexpr Type type = Type::blob;
  static Value encode(const Blob& v) { return v; }
  static Blob decode(const Value& v) {
    if(auto* p = std::get_if<Blob>(&v)) return *p;
    detail::type_mismatch();
  }
};

// UTC の時刻。
template <> struct Codec<std::chrono::sys_time<std::chrono::microseconds>> {
  using T = std::chrono::sys_time<std::chrono::microseconds>;
  static constexpr Type type = Type::timestamptz;
  static Value encode(T v) { return detail::format_datetime(v.time_since_epoch()); }
  static T decode(const Value& v) { return T(detail::parse_datetime(detail::text_of(v), true)); }
};

// タイムゾーンなしの時刻。変換せずに保存する。
template <> struct Codec<std::chrono::local_time<std::chrono::microseconds>> {
  using T = std::chrono::local_time<std::chrono::microseconds>;
  static constexpr Type type = Type::timestamp;
  static Value encode(T v) { return detail::format_datetime(v.time_since_epoch()); }
  static T decode(const Value& v) { return T(detail::parse_datetime(detail::text_of(v), false)); }
};

template <> struct Codec<std::chrono::year_month_day> {
  static constexpr Type type = Type::date;
  static Value encode(std::chrono::year_month_day v) { return detail::format_date(v); }
  static std::chrono::year_month_day decode(const Value& v) { return detail::parse_date(detail::text_of(v)); }
};

// 0 時からの経過時間。0 以上 24 時間未満。
template <> struct Codec<std::chrono::microseconds> {
  static constexpr Type type = Type::time;
  static Value encode(std::chrono::microseconds v) { return detail::format_time(v); }
  static std::chrono::microseconds decode(const Value& v) { return detail::parse_time(detail::text_of(v)); }
};

// enum class は列挙子の名前で保存する。
template <class T>
  requires std::is_scoped_enum_v<T>
struct Codec<T> {
  static constexpr Type type = Type::enumeration;
  static std::vector<std::string> values() {
    std::vector<std::string> out;
    template for(constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^T))) {
      static constexpr const char* name = std::define_static_string(std::meta::identifier_of(e));
      out.emplace_back(name);
    }
    return out;
  }
  static Value encode(T v) {
    template for(constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^T))) {
      static constexpr const char* name = std::define_static_string(std::meta::identifier_of(e));
      if(v == [:e:]) return std::string(name);
    }
    throw Error("unknown enum value");
  }
  static T decode(const Value& v) {
    const std::string& s = detail::text_of(v);
    template for(constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^T))) {
      static constexpr const char* name = std::define_static_string(std::meta::identifier_of(e));
      if(s == name) return [:e:];
    }
    throw Error("unknown enum value: " + s);
  }
};

template <int P, int S> struct Codec<Decimal<P, S>> {
  static constexpr Type type = Type::decimal;
  static constexpr int precision = P, scale = S;
  static Value encode(Decimal<P, S> v) { return Scaled{v.raw(), S}; }
  static Decimal<P, S> decode(const Value& v) {
    // SQLite は 10^S 倍の整数、他の DB は 10 進の文字列を返す。
    if(auto* i = std::get_if<std::int64_t>(&v)) return Decimal<P, S>::from_raw(*i);
    return Decimal<P, S>::parse(detail::text_of(v));
  }
};

template <> struct Codec<Uuid> {
  static constexpr Type type = Type::uuid;
  static Value encode(const Uuid& v) { return v.str(); }
  static Uuid decode(const Value& v) { return Uuid::parse(detail::text_of(v)); }
};

template <> struct Codec<Json> {
  static constexpr Type type = Type::json;
  static Value encode(const Json& v) { return v.text; }
  static Json decode(const Value& v) { return {detail::text_of(v)}; }
};

template <class T> struct unwrap_optional {
  using type = T;
  static constexpr bool nullable = false;
};
template <class T> struct unwrap_optional<std::optional<T>> {
  using type = T;
  static constexpr bool nullable = true;
};

template <class F> consteval Type type_of_field() {
  using V = typename unwrap_optional<F>::type;
  static_assert(std::same_as<V, bool> || !std::unsigned_integral<V>, "unsigned integers are not supported as columns");
  return Codec<V>::type;
}

template <class F> Value to_value(const F& v) {
  if constexpr(unwrap_optional<F>::nullable) {
    if(!v) return std::monostate{};
    return to_value(*v);
  } else {
    return Codec<F>::encode(v);
  }
}

template <class F> F from_value(const Value& v);

// from_value と同じだが、文字列と Blob はコピーせずに v から移動する。
template <class F> F take_value(Value& v) {
  using V = typename unwrap_optional<F>::type;
  if constexpr(std::same_as<V, std::string> || std::same_as<V, Blob>) {
    if(auto* p = std::get_if<V>(&v)) return F(std::move(*p));
  }
  return from_value<F>(v);
}

template <class F> F from_value(const Value& v) {
  if constexpr(unwrap_optional<F>::nullable) {
    if(std::holds_alternative<std::monostate>(v)) return std::nullopt;
    return from_value<typename unwrap_optional<F>::type>(v);
  } else {
    return Codec<F>::decode(v);
  }
}

} // namespace orm
