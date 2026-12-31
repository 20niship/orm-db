// C++26 reflection + annotation で構造体からスキーマを作る。
#pragma once
#include <concepts>
#include <cstring>
#include <limits>
#include <meta>
#include <optional>
#include <type_traits>

#include "orm/core.hpp"

namespace orm {

enum class OnDelete { no_action, cascade, set_null, restrict_ };

// すべての annotation は 1 つの型にまとめる (取り出し側が単純になる)。
struct Attr {
  enum Kind { primary_key, auto_increment, unique, index, max_length, default_sql, references, renamed_from, table };
  Kind kind;
  int number = 0;
  char text[64] = {};
  std::meta::info target = {};
  OnDelete on_delete = OnDelete::no_action;
};

namespace detail {
consteval Attr with_text(Attr::Kind kind, const char* s) {
  Attr a{kind};
  for(int i = 0; s[i]; ++i) {
    if(i >= 63) throw "annotation text is too long (max 63)";
    a.text[i] = s[i];
  }
  return a;
}
} // namespace detail

inline constexpr Attr primary_key{Attr::primary_key};
inline constexpr Attr auto_increment{Attr::auto_increment};
inline constexpr Attr unique{Attr::unique};
inline constexpr Attr index{Attr::index};
consteval Attr max_length(int n) {
  return {Attr::max_length, n};
}
// default_sql は SQL 式そのもの (例: "0", "'guest'", "CURRENT_TIMESTAMP")。
consteval Attr default_sql(const char* s) {
  return detail::with_text(Attr::default_sql, s);
}
consteval Attr references(std::meta::info column, OnDelete on_delete = OnDelete::no_action) {
  return {Attr::references, 0, {}, column, on_delete};
}
consteval Attr renamed_from(const char* s) {
  return detail::with_text(Attr::renamed_from, s);
}
consteval Attr table(const char* s) {
  return detail::with_text(Attr::table, s);
}

template <class T> struct unwrap_optional {
  using type = T;
  static constexpr bool nullable = false;
};
template <class T> struct unwrap_optional<std::optional<T>> {
  using type = T;
  static constexpr bool nullable = true;
};

enum class Type { boolean, int32, int64, real, text, blob };

template <class F> consteval Type type_of_field() {
  using V = typename unwrap_optional<F>::type;
  if constexpr(std::same_as<V, bool>)
    return Type::boolean;
  else if constexpr(std::signed_integral<V> && sizeof(V) <= 4)
    return Type::int32;
  else if constexpr(std::signed_integral<V>)
    return Type::int64;
  else if constexpr(std::floating_point<V>)
    return Type::real;
  else if constexpr(std::same_as<V, std::string>)
    return Type::text;
  else if constexpr(std::same_as<V, Blob>)
    return Type::blob;
  else
    static_assert(false, "unsupported column type (unsigned integers are not supported)");
}

template <class F> Value to_value(const F& v) {
  if constexpr(unwrap_optional<F>::nullable) {
    if(!v) return std::monostate{};
    return to_value(*v);
  } else if constexpr(std::integral<F>) {
    return static_cast<std::int64_t>(v);
  } else if constexpr(std::floating_point<F>) {
    return static_cast<double>(v);
  } else {
    return Value(v);
  }
}

template <class F> F from_value(const Value& v) {
  if constexpr(unwrap_optional<F>::nullable) {
    if(std::holds_alternative<std::monostate>(v)) return std::nullopt;
    return from_value<typename unwrap_optional<F>::type>(v);
  } else if constexpr(std::integral<F>) {
    if(auto* i = std::get_if<std::int64_t>(&v)) {
      if constexpr(!std::same_as<F, bool>)
        if(*i < std::numeric_limits<F>::min() || *i > std::numeric_limits<F>::max()) throw Error("integer column out of range");
      return static_cast<F>(*i);
    }
  } else if constexpr(std::floating_point<F>) {
    if(auto* d = std::get_if<double>(&v)) return static_cast<F>(*d);
    if(auto* i = std::get_if<std::int64_t>(&v)) return static_cast<F>(*i);
  } else {
    if(auto* p = std::get_if<F>(&v)) return *p;
  }
  if constexpr(!unwrap_optional<F>::nullable) throw Error("column type mismatch (or unexpected NULL)");
}

template <class T> consteval auto members() {
  return std::define_static_array(std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()));
}

consteval std::optional<Attr> find_attr(std::meta::info of, Attr::Kind kind) {
  for(auto a : std::meta::annotations_of_with_type(of, ^^Attr)) {
    Attr v = std::meta::extract<Attr>(a);
    if(v.kind == kind) return v;
  }
  return std::nullopt;
}

consteval const char* table_name_of(std::meta::info type) {
  if(auto a = find_attr(type, Attr::table)) return std::define_static_string(std::string_view(a->text));
  return std::define_static_string(std::meta::identifier_of(type));
}
consteval const char* column_name_of(std::meta::info member) {
  return std::define_static_string(std::meta::identifier_of(member));
}

template <class T> inline constexpr const char* table_name = table_name_of(^^T);

// ---- 実行時のスキーマ表現 (migration が使う) ----

struct Column {
  std::string name;
  Type type{};
  bool nullable = false, pk = false, auto_inc = false, unique = false, index = false;
  int max_len = 0;
  std::string def, ref_table, ref_column, renamed_from;
  OnDelete on_delete = OnDelete::no_action;
};
struct Table {
  std::string name;
  std::vector<Column> columns;
  std::string renamed_from;

  const Column* find(std::string_view n) const {
    for(auto& c : columns)
      if(c.name == n) return &c;
    return nullptr;
  }
};
using Schema = std::vector<Table>;

namespace detail {
struct StaticColumn {
  const char* name;
  bool pk, auto_inc, unique, index;
  int max_len;
  const char *def, *ref_table, *ref_column, *renamed_from;
  OnDelete on_delete;
};
consteval StaticColumn describe(std::meta::info m) {
  auto text = [&](Attr::Kind k) {
    auto a = find_attr(m, k);
    return std::define_static_string(a ? std::string_view(a->text) : std::string_view());
  };
  auto ref = find_attr(m, Attr::references);
  auto len = find_attr(m, Attr::max_length);
  return {column_name_of(m),
          find_attr(m, Attr::primary_key).has_value(),
          find_attr(m, Attr::auto_increment).has_value(),
          find_attr(m, Attr::unique).has_value(),
          find_attr(m, Attr::index).has_value(),
          len ? len->number : 0,
          text(Attr::default_sql),
          ref ? table_name_of(std::meta::parent_of(ref->target)) : "",
          ref ? column_name_of(ref->target) : "",
          text(Attr::renamed_from),
          ref ? ref->on_delete : OnDelete::no_action};
}
consteval const char* renamed_of(std::meta::info type) {
  auto a = find_attr(type, Attr::renamed_from);
  return std::define_static_string(a ? std::string_view(a->text) : std::string_view());
}
} // namespace detail

template <class T> Table table_of() {
  Table t{table_name<T>, {}, {}};
  static constexpr const char* renamed = detail::renamed_of(^^T);
  t.renamed_from = renamed;
  template for(constexpr auto m : members<T>()) {
    static constexpr auto c = detail::describe(m);
    using F = [:std::meta::type_of(m):];
    static_assert(!c.auto_inc || (c.pk && std::signed_integral<F>), "auto_increment needs an integer primary_key");
    t.columns.push_back({c.name, type_of_field<F>(), unwrap_optional<F>::nullable, c.pk, c.auto_inc, c.unique, c.index, c.max_len, c.def, c.ref_table, c.ref_column, c.renamed_from, c.on_delete});
  }
  return t;
}

template <class... Ts> Schema schema_of() {
  return {table_of<Ts>()...};
}

} // namespace orm
