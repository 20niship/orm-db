// クエリ組み立て。T が主テーブルで、J... は join したテーブル。
#pragma once
#include "orm/db.hpp"

namespace orm {
namespace detail {

struct QueryState {
  Frag joins;
  std::optional<Frag> where;
  Frag group;
  std::optional<Frag> having;
  std::vector<Frag> order;
  std::vector<std::string_view> outer; // left join したテーブル (列が NULL になりうる)
  std::optional<std::int64_t> limit, offset;
  bool distinct = false, for_update = false, all = false;
};

// a AND b
inline void and_also(std::optional<Frag>& a, const Frag& b) {
  if(!a) {
    a = b;
    return;
  }
  Frag both;
  both.add("(").add(*a).add(" AND ").add(b).add(")");
  a = std::move(both);
}

template <class Row, class... A> consteval bool assigns_each_member_once() {
  if(sizeof...(A) != members<Row>().size()) return false;
  for(auto m : members<Row>())
    if(((A::out == m) + ...) != 1) return false;
  return true;
}

// SELECT list FROM table ...
Frag select_sql(const char* table, const Frag& list, const QueryState& s, Dialect d);

} // namespace detail

template <class T, class... J> class Query {
  template <class U> static constexpr bool has = std::same_as<U, T> || (std::same_as<U, J> || ...);
  template <class... U> static consteval bool joined(std::type_identity<Expr<U...>>) { return (has<U> && ...); }
  template <class... U> static consteval bool joined(std::type_identity<Order<U...>>) { return (has<U> && ...); }
  // Col, Agg, As が参照するテーブルが揃っているか。
  template <class E> static consteval bool usable() { return joined(std::type_identity<typename E::Scope>{}); }

public:
  explicit Query(Db& db, detail::QueryState state = {}) : db_(db), s_(std::move(state)) {}

  template <class... U> Query& where(const Expr<U...>& e) {
    static_assert(joined(std::type_identity<Expr<U...>>{}), "where() uses a table that is not joined");
    detail::and_also(s_.where, e.f);
    return *this;
  }
  // 列か式だけを受け付ける (文字列の列名は渡せない)。
  template <class... C>
    requires(requires {
      typename C::Scope;
      C::ref();
    } && ...)
  Query& group_by(C...) {
    static_assert((usable<C>() && ...), "group_by() uses a table that is not joined");
    ((s_.group.add(s_.group.parts.empty() ? "" : ", ").add(C::ref())), ...);
    return *this;
  }
  template <class... U> Query& having(const Expr<U...>& e) {
    static_assert(joined(std::type_identity<Expr<U...>>{}), "having() uses a table that is not joined");
    detail::and_also(s_.having, e.f);
    return *this;
  }
  Query& distinct() {
    s_.distinct = true;
    return *this;
  }
  // references() を持つメンバで join する。参照元と参照先の片方がクエリにあり、もう片方を足す。
  template <std::meta::info Fk> auto inner_join() const { return join<Fk>(" INNER JOIN "); }
  template <std::meta::info Fk> auto left_join() const { return join<Fk>(" LEFT JOIN "); }
  template <class... U> Query& order_by(const Order<U...>& o) {
    static_assert(joined(std::type_identity<Order<U...>>{}), "order_by() uses a table that is not joined");
    Frag f = o.f;
    // NULL の並びを SQLite / MySQL (昇順で先頭) に揃える。NULL にならない列には付けない (index を使えるように)。
    if(db_.dialect() == Dialect::postgres && (o.nullable || (std::ranges::contains(s_.outer, std::string_view(table_name<U>)) || ...))) f.add(o.desc ? " NULLS LAST" : " NULLS FIRST");
    s_.order.push_back(std::move(f));
    return *this;
  }
  Query& limit(std::int64_t n) {
    s_.limit = non_negative(n);
    return *this;
  }
  Query& offset(std::int64_t n) {
    s_.offset = non_negative(n);
    return *this;
  }
  // 読んだ行を transaction の終わりまで lock する。SQLite は何もしない (書き込みの transaction は 1 つだけ)。
  Query& for_update() {
    s_.for_update = true;
    return *this;
  }
  // where なしの update/remove は .all() を明示しないと失敗する。
  Query& all_rows() {
    s_.all = true;
    return *this;
  }

  // T の行を返す。join で行が増えれば同じ行が複数回現れる。
  std::vector<T> all();
  std::optional<T> first();
  std::int64_t count();
  // Row の全メンバに col<...>.as<^^Row::m>() か集計の .as<^^Row::m>() を 1 つずつ割り当てる。
  template <class Row, class... A> std::vector<Row> select(const A&... items) {
    static_assert((usable<A>() && ...), "select() uses a table that is not joined");
    static_assert(detail::assigns_each_member_once<Row, A...>(), "select<Row>() must assign each member of Row exactly once");
    static_assert((fits<Row, A>() && ...), "select<Row>() member type does not match the expression (use std::optional for nullable results)");
    Frag list;
    bool first = true;
    ((list.add(first ? "" : ", ").add(items.ref()), first = false), ...);
    std::vector<Row> out;
    db_.run_each(detail::select_sql(table_name<T>, list, s_, db_.dialect()), [&](std::vector<Value>& r) {
      Row& row = out.emplace_back();
      std::size_t i = 0;
      ((row.[:A::out:] = detail::read_result<typename A::Result>(r.at(i++))), ...);
    });
    return out;
  }
  // 1 つの列か集計だけを読む。
  template <class E> std::vector<typename E::Result> select_column(const E& e) {
    static_assert(usable<E>(), "select_column() uses a table that is not joined");
    std::vector<typename E::Result> out;
    db_.run_each(detail::select_sql(table_name<T>, e.ref(), s_, db_.dialect()), [&](std::vector<Value>& r) { out.push_back(detail::read_result<typename E::Result>(r.at(0))); });
    return out;
  }
  template <class... A> std::int64_t update(const A&... assigns);
  std::int64_t remove();

private:
  static std::int64_t non_negative(std::int64_t n) {
    if(n < 0) throw Error("limit/offset must not be negative");
    return n;
  }
  // 式の値が NULL になりうるなら std::optional で受ける。そうでないメンバを optional にするのはよい。
  template <class Row, class A> static consteval bool fits() {
    if constexpr(std::meta::parent_of(A::out) != ^^Row) {
      return false;
    } else {
      using F = [:std::meta::type_of(A::out):];
      return std::same_as<F, typename A::Result> || std::same_as<F, std::optional<typename A::Result>>;
    }
  }
  template <std::meta::info Fk> auto join(const char* kind) const {
    static_assert(find_attr(Fk, Attr::references).has_value(), "join needs a member with references()");
    static constexpr std::meta::info Key = detail::referenced_member(Fk);
    using Child = [:std::meta::parent_of(Fk):];
    using Parent = [:std::meta::parent_of(Key):];
    static_assert(has<Child> != has<Parent>, "join needs exactly one of the two tables already in the query (no self join)");
    using New = std::conditional_t<has<Child>, Parent, Child>;
    detail::QueryState s = s_;
    s.joins.add(kind).id(table_name<New>).add(" ON ").add(Col<Fk>::ref()).add(" = ").add(Col<Key>::ref());
    if(std::string_view(kind) == " LEFT JOIN ") s.outer.push_back(table_name<New>);
    return Query<T, J..., New>(db_, std::move(s));
  }
  void add_where(Frag& f) const {
    if(s_.where) f.add(" WHERE ").add(*s_.where);
  }
  void require_where() const {
    static_assert(sizeof...(J) == 0, "update/remove does not support join");
    if(!s_.where && !s_.all) throw Error("update/remove without where(); call all_rows() if intended");
    // order_by/limit を無視して全件書き換えるのを防ぐ。
    if(s_.limit || s_.offset || !s_.order.empty()) throw Error("update/remove does not support order_by/limit/offset");
    if(!s_.group.parts.empty() || s_.having || s_.distinct) throw Error("update/remove does not support group_by/having/distinct");
    if(s_.for_update) throw Error("update/remove does not support for_update");
  }
  Db& db_;
  detail::QueryState s_;
};

template <class T, class... J> std::vector<T> Query<T, J...>::all() {
  std::vector<T> out;
  const Frag f = detail::select_sql(table_name<T>, detail::column_list<T>(db_.dialect()), s_, db_.dialect());
  db_.run_each(f, [&](std::vector<Value>& row) { out.push_back(detail::read_row<T>(row)); });
  return out;
}

template <class T, class... J> std::optional<T> Query<T, J...>::first() {
  Query q = *this; // all() が例外を投げても、このクエリの limit を変えない
  q.s_.limit = std::min<std::int64_t>(s_.limit.value_or(1), 1);
  auto rows = q.all();
  if(rows.empty()) return std::nullopt;
  return std::move(rows.front());
}

template <class T, class... J> std::int64_t Query<T, J...>::count() {
  Frag f;
  if(s_.distinct || s_.having || !s_.group.parts.empty()) { // まとめた後の行を数える
    detail::QueryState s = s_;
    s.order.clear();
    s.limit.reset();
    s.offset.reset();
    s.for_update = false;
    Frag list;
    if(s.distinct)
      list = detail::column_list<T>(db_.dialect());
    else // SQLite は、group by のない having には集計の select が必要
      list.add(s.group.parts.empty() ? "COUNT(*)" : "1");
    f.add("SELECT COUNT(*) FROM (").add(detail::select_sql(table_name<T>, list, s, db_.dialect())).add(") AS orm_count");
  } else {
    f.add("SELECT COUNT(*) FROM ").id(table_name<T>).add(s_.joins);
    add_where(f);
  }
  return from_value<std::int64_t>(db_.run(f).rows.at(0).at(0));
}

template <class T, class... J> template <class... A> std::int64_t Query<T, J...>::update(const A&... assigns) {
  static_assert(sizeof...(A) > 0 && (std::same_as<A, Assign<T>> && ...), "update() takes col<...>.set(value)");
  require_where();
  Frag f;
  f.add("UPDATE ").id(table_name<T>).add(" SET ");
  bool first = true;
  ((f.add(first ? "" : ", ").id(assigns.column).add(" = ").val(assigns.value), first = false), ...);
  add_where(f);
  return db_.run(f).affected;
}

template <class T, class... J> std::int64_t Query<T, J...>::remove() {
  require_where();
  Frag f;
  f.add("DELETE FROM ").id(table_name<T>);
  add_where(f);
  return db_.run(f).affected;
}

} // namespace orm
