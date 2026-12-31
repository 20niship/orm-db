// クエリ組み立て。T が主テーブルで、J... は join したテーブル。
#pragma once
#include "orm/db.hpp"

namespace orm {
namespace detail {

struct QueryState {
  Frag joins;
  std::optional<Frag> where;
  std::vector<Frag> order;
  std::optional<std::int64_t> limit, offset;
  bool all = false;
};

// SELECT list FROM table ...
Frag select_sql(const char* table, const Frag& list, const QueryState& s, Dialect d);

} // namespace detail

template <class T, class... J> class Query {
  template <class U> static constexpr bool has = std::same_as<U, T> || (std::same_as<U, J> || ...);
  template <class... U> static consteval bool joined(std::type_identity<Expr<U...>>) { return (has<U> && ...); }
  template <class... U> static consteval bool joined(std::type_identity<Order<U...>>) { return (has<U> && ...); }

public:
  explicit Query(Db& db, detail::QueryState state = {}) : db_(db), s_(std::move(state)) {}

  template <class... U> Query& where(const Expr<U...>& e) {
    static_assert(joined(std::type_identity<Expr<U...>>{}), "where() uses a table that is not joined");
    if(s_.where) {
      Frag both;
      both.add("(").add(*s_.where).add(" AND ").add(e.f).add(")");
      s_.where = std::move(both);
    } else {
      s_.where = e.f;
    }
    return *this;
  }
  // references() を持つメンバで join する。参照元と参照先の片方がクエリにあり、もう片方を足す。
  template <std::meta::info Fk> auto inner_join() const { return join<Fk>(" INNER JOIN "); }
  template <std::meta::info Fk> auto left_join() const { return join<Fk>(" LEFT JOIN "); }
  template <class... U> Query& order_by(const Order<U...>& o) {
    static_assert(joined(std::type_identity<Order<U...>>{}), "order_by() uses a table that is not joined");
    s_.order.push_back(o.f);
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
  // where なしの update/remove は .all() を明示しないと失敗する。
  Query& all_rows() {
    s_.all = true;
    return *this;
  }

  // T の行を返す。join で行が増えれば同じ行が複数回現れる。
  std::vector<T> all();
  std::optional<T> first();
  std::int64_t count();
  template <class... A> std::int64_t update(const A&... assigns);
  std::int64_t remove();

private:
  static std::int64_t non_negative(std::int64_t n) {
    if(n < 0) throw Error("limit/offset must not be negative");
    return n;
  }
  template <std::meta::info Fk> auto join(const char* kind) const {
    static_assert(find_attr(Fk, Attr::references).has_value(), "join needs a member with references()");
    static constexpr std::meta::info Key = find_attr(Fk, Attr::references)->target;
    using Child = [:std::meta::parent_of(Fk):];
    using Parent = [:std::meta::parent_of(Key):];
    static_assert(has<Child> != has<Parent>, "join needs exactly one of the two tables already in the query (no self join)");
    using New = std::conditional_t<has<Child>, Parent, Child>;
    detail::QueryState s = s_;
    s.joins.add(kind).id(table_name<New>).add(" ON ").add(Col<Fk>::ref()).add(" = ").add(Col<Key>::ref());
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
  }
  Db& db_;
  detail::QueryState s_;
};

template <class T, class... J> std::vector<T> Query<T, J...>::all() {
  std::vector<T> out;
  for(auto& row : db_.run(detail::select_sql(table_name<T>, detail::column_list<T>(), s_, db_.dialect())).rows) out.push_back(detail::read_row<T>(row));
  return out;
}

template <class T, class... J> std::optional<T> Query<T, J...>::first() {
  const auto saved = s_.limit;
  s_.limit = 1;
  auto rows = all();
  s_.limit = saved;
  if(rows.empty()) return std::nullopt;
  return std::move(rows.front());
}

template <class T, class... J> std::int64_t Query<T, J...>::count() {
  Frag f;
  f.add("SELECT COUNT(*) FROM ").id(table_name<T>).add(s_.joins);
  add_where(f);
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
