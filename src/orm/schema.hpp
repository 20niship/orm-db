// C++26 reflection + annotation で構造体からスキーマを作る。
#pragma once
#include <cstring>
#include <meta>

#include "orm/codec.hpp"

namespace orm {

enum class OnDelete { no_action, cascade, set_null, restrict_ };

// すべての annotation は 1 つの型にまとめる (取り出し側が単純になる)。
struct Attr {
  enum Kind { primary_key, auto_increment, unique, index, max_length, default_sql, references, renamed_from, table, column, composite_index, composite_unique };
  Kind kind;
  int number = 0;
  char text[128] = {};
  std::meta::info target = {};
  OnDelete on_delete = OnDelete::no_action;
};

namespace detail {
consteval Attr with_text(Attr::Kind kind, const char* s) {
  Attr a{kind};
  for(int i = 0; s[i]; ++i) {
    if(i >= 127) throw "annotation text is too long (max 127)";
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
// まだ定義していない struct を参照する場合 (循環 FK)。struct B; と前方宣言して references(^^B, "id") と書く。
consteval Attr references(std::meta::info type, const char* column, OnDelete on_delete = OnDelete::no_action) {
  Attr a = detail::with_text(Attr::references, column);
  a.target = std::meta::dealias(type);
  a.on_delete = on_delete;
  return a;
}
consteval Attr renamed_from(const char* s) {
  return detail::with_text(Attr::renamed_from, s);
}
consteval Attr table(const char* s) {
  return detail::with_text(Attr::table, s);
}
// DB の列名。C++ の名前にできない列に使う。
consteval Attr column(const char* s) {
  return detail::with_text(Attr::column, s);
}
// struct に付ける複合 index / unique。"a,b" のように DB の列名をカンマで区切る (空白は入れない)。
consteval Attr composite_index(const char* columns) {
  return detail::with_text(Attr::composite_index, columns);
}
consteval Attr composite_unique(const char* columns) {
  return detail::with_text(Attr::composite_unique, columns);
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
  if(auto a = find_attr(member, Attr::column)) return std::define_static_string(std::string_view(a->text));
  return std::define_static_string(std::meta::identifier_of(member));
}

template <class T> inline constexpr const char* table_name = table_name_of(^^T);

namespace detail {
// references() の参照先のメンバ。型と列名で指定した場合は、ここで (定義が揃ってから) 探す。
consteval std::meta::info referenced_member(std::meta::info m) {
  const Attr a = *find_attr(m, Attr::references);
  if(!std::meta::is_type(a.target)) return a.target;
  for(auto member : std::meta::nonstatic_data_members_of(a.target, std::meta::access_context::unchecked()))
    if(std::string_view(column_name_of(member)) == std::string_view(a.text)) return member;
  throw "references() names an unknown column";
}
} // namespace detail

// ---- 実行時のスキーマ表現 (migration が使う) ----

struct Column {
  std::string name;
  Type type{};
  bool nullable = false, pk = false, auto_inc = false, unique = false, index = false;
  int max_len = 0;
  std::string def{}, ref_table{}, ref_column{}, renamed_from{};
  OnDelete on_delete = OnDelete::no_action;
  int precision = 0, scale = 0;      // Decimal
  std::vector<std::string> values{}; // enum の列挙子の名前
  bool composite = false;            // 複合 index の列 (diff が設定する。保存しない)
  std::string db_type{};             // introspect で、対応する型がない列の DB の型 (保存しない)
};
struct IndexDef {
  std::vector<std::string> columns;
  bool unique = false;
  bool operator==(const IndexDef&) const = default;
};
struct Table {
  std::string name;
  std::vector<Column> columns;
  std::string renamed_from;
  std::vector<IndexDef> indexes{}; // 複合 index / unique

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
          ref ? table_name_of(std::meta::parent_of(referenced_member(m))) : "",
          ref ? column_name_of(referenced_member(m)) : "",
          text(Attr::renamed_from),
          ref ? ref->on_delete : OnDelete::no_action};
}
consteval const char* renamed_of(std::meta::info type) {
  auto a = find_attr(type, Attr::renamed_from);
  return std::define_static_string(a ? std::string_view(a->text) : std::string_view());
}
struct StaticIndex {
  const char* columns; // カンマ区切り
  bool unique;
};
template <class T> consteval auto composite_indexes() {
  std::vector<StaticIndex> out;
  for(auto annotation : std::meta::annotations_of_with_type(^^T, ^^Attr)) {
    const Attr a = std::meta::extract<Attr>(annotation);
    if(a.kind != Attr::composite_index && a.kind != Attr::composite_unique) continue;
    // 列名の打ち間違いはコンパイルエラーにする。
    std::string_view rest = a.text;
    while(true) {
      const auto comma = rest.find(',');
      const auto name = rest.substr(0, comma);
      bool found = false;
      for(auto m : members<T>()) found = found || name == column_name_of(m);
      if(!found) throw "composite_index / composite_unique names an unknown column";
      if(comma == rest.npos) break;
      rest.remove_prefix(comma + 1);
    }
    out.push_back({std::define_static_string(std::string_view(a.text)), a.kind == Attr::composite_unique});
  }
  return std::define_static_array(out);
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
    Column col{c.name, type_of_field<F>(), unwrap_optional<F>::nullable, c.pk, c.auto_inc, c.unique, c.index, c.max_len, c.def, c.ref_table, c.ref_column, c.renamed_from, c.on_delete};
    using C = Codec<typename unwrap_optional<F>::type>;
    if constexpr(requires { C::values(); }) col.values = C::values();
    if constexpr(requires { C::precision; }) col.precision = C::precision, col.scale = C::scale;
    t.columns.push_back(std::move(col));
  }
  static constexpr auto composites = detail::composite_indexes<T>();
  for(const auto& index : composites) {
    IndexDef def{{}, index.unique};
    std::string_view rest = index.columns;
    for(auto comma = rest.find(','); comma != rest.npos; comma = rest.find(',')) {
      def.columns.emplace_back(rest.substr(0, comma));
      rest.remove_prefix(comma + 1);
    }
    def.columns.emplace_back(rest);
    t.indexes.push_back(std::move(def));
  }
  return t;
}

template <class... Ts> Schema schema_of() {
  return {table_of<Ts>()...};
}

} // namespace orm
