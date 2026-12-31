// C++ の型と Value の変換。独自の型は Codec<T> を特殊化して追加する。
#pragma once
#include <concepts>
#include <limits>
#include <optional>
#include <type_traits>

#include "orm/core.hpp"

namespace orm {

// 列の型。snapshot に数値で保存するので、追加は末尾にする。
enum class Type { boolean, int32, int64, real, text, blob };

// 特殊化には type (列の型)、encode、decode を定義する。NULL (std::optional) は Codec の外で扱う。
template <class T> struct Codec {
  static_assert(false, "unsupported column type (specialize orm::Codec<T>)");
};

namespace detail {
[[noreturn]] inline void type_mismatch() {
  throw Error("column type mismatch (or unexpected NULL)");
}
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

template <class F> F from_value(const Value& v) {
  if constexpr(unwrap_optional<F>::nullable) {
    if(std::holds_alternative<std::monostate>(v)) return std::nullopt;
    return from_value<typename unwrap_optional<F>::type>(v);
  } else {
    return Codec<F>::decode(v);
  }
}

} // namespace orm
