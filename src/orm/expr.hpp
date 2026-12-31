// SQL 断片と型付き条件式。式は参照するテーブルの型を持つ。
#pragma once
#include <algorithm>
#include <charconv>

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
  bool desc = false, nullable = false;
};
template <class T> struct Assign {
  std::string column;
  Value value;
};

namespace detail {
// 暗黙変換で値が変わる組み合わせ (1.5 -> 1、int64 -> int32、2 -> true)。整数リテラル (int) は許す。
template <class A, class V>
concept lossy = std::is_arithmetic_v<A> && std::is_arithmetic_v<V> &&
                ((std::is_floating_point_v<A> && std::is_integral_v<V>) || (std::is_same_v<V, bool> && !std::is_same_v<A, bool>) ||
                 (std::is_integral_v<A> && std::is_integral_v<V> && std::numeric_limits<A>::digits > std::max(std::numeric_limits<V>::digits, std::numeric_limits<int>::digits)));
} // namespace detail

// select<Row>() の 1 項目。Out は値を受け取る Row のメンバ。
template <std::meta::info Out, class R, class... T> struct As {
  static constexpr std::meta::info out = Out;
  using Result = R;
  using Scope = Expr<T...>;
  Frag f;
  Frag ref() const { return f; }
};

// 集計式。R は結果の型。count 以外は対象の行がなければ NULL なので std::optional になる。
template <class R, class... T> struct Agg {
  using Result = R;
  using Scope = Expr<T...>;
  using V = typename unwrap_optional<R>::type;
  Frag f;

  Frag ref() const { return f; }
  Expr<T...> cmp(const char* op, const V& v) const {
    Expr<T...> e{f};
    e.f.add(op).val(to_value(v));
    return e;
  }
  Expr<T...> operator==(const V& v) const { return cmp(" = ", v); }
  Expr<T...> operator!=(const V& v) const { return cmp(" <> ", v); }
  Expr<T...> operator<(const V& v) const { return cmp(" < ", v); }
  Expr<T...> operator<=(const V& v) const { return cmp(" <= ", v); }
  Expr<T...> operator>(const V& v) const { return cmp(" > ", v); }
  Expr<T...> operator>=(const V& v) const { return cmp(" >= ", v); }
  template <detail::lossy<V> A> Expr<T...> operator==(A) const = delete;
  template <detail::lossy<V> A> Expr<T...> operator!=(A) const = delete;
  template <detail::lossy<V> A> Expr<T...> operator<(A) const = delete;
  template <detail::lossy<V> A> Expr<T...> operator<=(A) const = delete;
  template <detail::lossy<V> A> Expr<T...> operator>(A) const = delete;
  template <detail::lossy<V> A> Expr<T...> operator>=(A) const = delete;
  Order<T...> asc() const { return {Frag(f).add(" ASC"), false, unwrap_optional<R>::nullable}; }
  Order<T...> desc() const { return {Frag(f).add(" DESC"), true, unwrap_optional<R>::nullable}; }
  template <std::meta::info Out> As<Out, R, T...> as() const { return {f}; }
};

namespace detail {
// 整数や AVG の集計は、DB によって 10 進の文字列で返る。
template <class R> R read_result(const Value& v) {
  using V = typename unwrap_optional<R>::type;
  if constexpr(std::same_as<V, std::int64_t> || std::same_as<V, double>) {
    if(auto* s = std::get_if<std::string>(&v)) {
      V out{};
      const auto r = std::from_chars(s->data(), s->data() + s->size(), out);
      if(r.ec != std::errc() || r.ptr != s->data() + s->size()) throw Error("aggregate result out of range");
      return out;
    }
  }
  return from_value<R>(v);
}

template <class V> inline constexpr bool is_decimal = false;
template <int P, int S> inline constexpr bool is_decimal<Decimal<P, S>> = true;
// 合計は元の桁数を超えうるので、Decimal は 18 桁にする。
template <class V> struct Sum {
  using type = std::conditional_t<std::floating_point<V>, double, std::int64_t>;
};
template <int P, int S> struct Sum<Decimal<P, S>> {
  using type = Decimal<18, S>;
};

template <class V>
concept Number = (std::integral<V> && !std::same_as<V, bool>) || std::floating_point<V>;
// MIN / MAX が 3 DB で同じ順序になる型。
template <class V>
concept Ordered = Number<V> || is_decimal<V> || std::same_as<V, std::string> || std::same_as<V, std::chrono::sys_time<std::chrono::microseconds>> ||
                  std::same_as<V, std::chrono::local_time<std::chrono::microseconds>> || std::same_as<V, std::chrono::year_month_day> || std::same_as<V, std::chrono::microseconds>;

template <class R, class M> Agg<R, M> aggregate(const char* open, const Frag& column, const char* close = ")") {
  Agg<R, M> a;
  a.f.add(open).add(column).add(close);
  return a;
}
} // namespace detail

template <std::meta::info M> struct Col {
  using Model = [:std::meta::parent_of(M):];
  using Field = [:std::meta::type_of(M):];
  using V = typename unwrap_optional<Field>::type;
  using Result = Field;
  using Scope = Expr<Model>;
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
  template <detail::lossy<V> A> Expr<Model> operator==(A) const = delete;
  template <detail::lossy<V> A> Expr<Model> operator!=(A) const = delete;
  template <detail::lossy<V> A> Expr<Model> operator<(A) const = delete;
  template <detail::lossy<V> A> Expr<Model> operator<=(A) const = delete;
  template <detail::lossy<V> A> Expr<Model> operator>(A) const = delete;
  template <detail::lossy<V> A> Expr<Model> operator>=(A) const = delete;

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
  // like はパターンをそのまま使う。ユーザー入力の部分一致には contains/starts_with/ends_with を使う。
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
  Expr<Model> ends_with(std::string_view s) const
    requires std::same_as<V, std::string>
  {
    return escaped_like("%" + escape(s));
  }
  Expr<Model> is_null() const
    requires unwrap_optional<Field>::nullable
  {
    Expr<Model> e{ref()};
    e.f.add(" IS NULL");
    return e;
  }
  Order<Model> asc() const { return {ref().add(" ASC"), false, unwrap_optional<Field>::nullable}; }
  Order<Model> desc() const { return {ref().add(" DESC"), true, unwrap_optional<Field>::nullable}; }
  Assign<Model> set(const Field& v) const { return {name, to_value(v)}; }
  template <detail::lossy<V> A> Assign<Model> set(A) const = delete;
  template <std::meta::info Out> As<Out, Field, Model> as() const { return {ref()}; }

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

// ---- 集計 ----
inline Agg<std::int64_t> count() {
  Agg<std::int64_t> a;
  a.f.add("COUNT(*)");
  return a;
}
// NULL でない行を数える。left join の相手がない行は 0 になる。
template <std::meta::info M> auto count(Col<M>) {
  return detail::aggregate<std::int64_t, typename Col<M>::Model>("COUNT(", Col<M>::ref());
}
template <std::meta::info M> auto sum(Col<M>) {
  using V = typename Col<M>::V;
  static_assert(detail::Number<V> || detail::is_decimal<V>, "sum() needs a numeric or Decimal column");
  return detail::aggregate<std::optional<typename detail::Sum<V>::type>, typename Col<M>::Model>("SUM(", Col<M>::ref());
}
template <std::meta::info M> auto avg(Col<M>) {
  static_assert(detail::Number<typename Col<M>::V>, "avg() needs an integer or floating point column");
  // 0e0 を足して浮動小数で平均する (整数のままだと MySQL は小数 4 桁に丸める)。
  return detail::aggregate<std::optional<double>, typename Col<M>::Model>("AVG(", Col<M>::ref(), " + 0e0)");
}
template <std::meta::info M> auto min(Col<M>) {
  static_assert(detail::Ordered<typename Col<M>::V>, "min() does not support this column type");
  return detail::aggregate<std::optional<typename Col<M>::V>, typename Col<M>::Model>("MIN(", Col<M>::ref());
}
template <std::meta::info M> auto max(Col<M>) {
  static_assert(detail::Ordered<typename Col<M>::V>, "max() does not support this column type");
  return detail::aggregate<std::optional<typename Col<M>::V>, typename Col<M>::Model>("MAX(", Col<M>::ref());
}

} // namespace orm
