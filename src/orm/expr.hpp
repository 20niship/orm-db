// SQL 断片と型付き条件式。式は参照するテーブルの型を持つ。
#pragma once
#include <algorithm>

#include "orm/schema.hpp"

namespace orm {

// SQL 断片。識別子は方言ごとに quote し、値は必ず bind する。
struct Ident {
  std::string name, table{}; // table があれば "table"."name"
};
struct Frag {
  std::vector<std::variant<std::string, Ident, Value>> parts;
  Frag& add(std::string s) {
    parts.emplace_back(std::move(s));
    return *this;
  }
  Frag& id(std::string s) {
    parts.emplace_back(Ident{std::move(s)});
    return *this;
  }
  Frag& column(std::string table, std::string name) {
    parts.emplace_back(Ident{std::move(name), std::move(table)});
    return *this;
  }
  Frag& val(Value v) {
    parts.emplace_back(std::move(v));
    return *this;
  }
  Frag& add(const Frag& f) {
    parts.insert(parts.end(), f.parts.begin(), f.parts.end());
    return *this;
  }
  void render(Dialect d, std::string& sql, std::vector<Value>& params) const;
};

template <class... T> struct Expr;

namespace detail {
// 2 つの式が参照するテーブルをまとめた型。
consteval std::meta::info merge_tables(std::meta::info a, std::meta::info b) {
  std::vector<std::meta::info> out;
  for(auto t : std::meta::template_arguments_of(std::meta::dealias(a))) out.push_back(t);
  for(auto t : std::meta::template_arguments_of(std::meta::dealias(b)))
    if(!std::ranges::contains(out, t)) out.push_back(t);
  return std::meta::substitute(^^Expr, out);
}
} // namespace detail

// T... のテーブルを参照する条件式。そのすべてがクエリに含まれないと where に渡せない。
template <class... T> struct Expr {
  Frag f;
};

namespace detail {
template <class R, class A, class B> R combine(const A& a, const char* op, const B& b) {
  R r;
  r.f.add("(").add(a.f).add(op).add(b.f).add(")");
  return r;
}
} // namespace detail

template <class... A, class... B> auto operator&&(const Expr<A...>& a, const Expr<B...>& b) {
  return detail::combine<typename[:detail::merge_tables(^^Expr<A...>, ^^Expr<B...>):]>(a, " AND ", b);
}
template <class... A, class... B> auto operator||(const Expr<A...>& a, const Expr<B...>& b) {
  return detail::combine<typename[:detail::merge_tables(^^Expr<A...>, ^^Expr<B...>):]>(a, " OR ", b);
}
template <class... T> Expr<T...> operator!(const Expr<T...>& a) {
  Expr<T...> r;
  r.f.add("(NOT ").add(a.f).add(")");
  return r;
}

template <class... T> struct Order {
  Frag f;
};
template <class T> struct Assign {
  std::string column;
  Value value;
};

template <std::meta::info M> struct Col {
  using Model = [:std::meta::parent_of(M):];
  using Field = [:std::meta::type_of(M):];
  using V = typename unwrap_optional<Field>::type;
  static constexpr const char* name = column_name_of(M);

  static Frag ref() {
    Frag f;
    f.column(table_name<Model>, name);
    return f;
  }
  static Expr<Model> cmp(const char* op, const V& v) {
    Expr<Model> e{ref()};
    e.f.add(op).val(to_value(v));
    return e;
  }
  Expr<Model> operator==(const V& v) const { return cmp(" = ", v); }
  Expr<Model> operator!=(const V& v) const { return cmp(" <> ", v); }
  Expr<Model> operator<(const V& v) const { return cmp(" < ", v); }
  Expr<Model> operator<=(const V& v) const { return cmp(" <= ", v); }
  Expr<Model> operator>(const V& v) const { return cmp(" > ", v); }
  Expr<Model> operator>=(const V& v) const { return cmp(" >= ", v); }

  Expr<Model> in(const std::vector<V>& values) const {
    Expr<Model> e;
    if(values.empty()) {
      e.f.add("1 = 0");
      return e;
    }
    e.f = ref();
    e.f.add(" IN (");
    for(std::size_t i = 0; i < values.size(); ++i) e.f.add(i ? ", " : "").val(to_value(values[i]));
    e.f.add(")");
    return e;
  }
  // like はパターンをそのまま使う。ユーザー入力の部分一致には contains/starts_with を使う。
  Expr<Model> like(std::string pattern) const
    requires std::same_as<V, std::string>
  {
    return cmp(" LIKE ", pattern);
  }
  Expr<Model> contains(std::string_view s) const
    requires std::same_as<V, std::string>
  {
    return escaped_like("%" + escape(s) + "%");
  }
  Expr<Model> starts_with(std::string_view s) const
    requires std::same_as<V, std::string>
  {
    return escaped_like(escape(s) + "%");
  }
  Expr<Model> is_null() const
    requires unwrap_optional<Field>::nullable
  {
    Expr<Model> e{ref()};
    e.f.add(" IS NULL");
    return e;
  }
  Order<Model> asc() const { return {ref().add(" ASC")}; }
  Order<Model> desc() const { return {ref().add(" DESC")}; }
  Assign<Model> set(const Field& v) const { return {name, to_value(v)}; }

private:
  static std::string escape(std::string_view s) {
    std::string out;
    for(char c : s) {
      if(c == '%' || c == '_' || c == '!') out += '!';
      out += c;
    }
    return out;
  }
  static Expr<Model> escaped_like(std::string pattern) {
    Expr<Model> e = cmp(" LIKE ", pattern);
    e.f.add(" ESCAPE '!'");
    return e;
  }
};
template <std::meta::info M> inline constexpr Col<M> col{};

} // namespace orm
