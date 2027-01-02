// 型付きクエリ、CRUD、relation、transaction、生SQL、接続プール。
#pragma once
#include <algorithm>
#include <chrono>
#include <functional>
#include <map>
#include <thread>

#include "orm/expr.hpp"

namespace orm {

namespace detail {
template <class T> Frag build_column_list() {
  Frag f;
  bool first = true;
  template for(constexpr auto m : members<T>()) {
    static constexpr const char* n = column_name_of(m);
    f.add(first ? "" : ", ").column(table_name<T>, n);
    first = false;
  }
  return f;
}
// 検索のたびに組み立てないように、方言ごとに 1 回だけ文字列にする。
template <class T> const Frag& column_list(Dialect d) {
  static const std::array<Frag, 3> lists = [] {
    std::array<Frag, 3> out;
    for(const Dialect each : {Dialect::sqlite, Dialect::postgres, Dialect::mysql}) {
      std::string sql;
      std::vector<Value> params;
      build_column_list<T>().render(each, sql, params);
      out[static_cast<std::size_t>(each)].add(std::move(sql));
    }
    return out;
  }();
  return lists[static_cast<std::size_t>(d)];
}
// 文字列と Blob は row から移動する。
template <class T> T read_row(std::vector<Value>& row) {
  T out{};
  std::size_t i = 0;
  template for(constexpr auto m : members<T>()) {
    using F = [:std::meta::type_of(m):];
    out.[:m:] = take_value<F>(row.at(i++));
  }
  return out;
}
// 自分のテーブルを参照する FK があるか。
template <class T> consteval bool references_self() {
  for(auto m : members<T>())
    if(find_attr(m, Attr::references) && std::meta::parent_of(referenced_member(m)) == ^^T) return true;
  return false;
}
// references() を持つメンバの参照先メンバと、その struct。
template <std::meta::info Fk> consteval std::meta::info referenced_key() {
  static_assert(find_attr(Fk, Attr::references).has_value(), "relation needs a member with references()");
  return referenced_member(Fk);
}
template <std::meta::info Fk> using Referenced = [:std::meta::parent_of(referenced_key<Fk>()):];
// relation はキーを C++ の値で受け渡すので、FK と参照先の幅が違うと切り詰められて別の行が返る。
template <std::meta::info Fk> consteval void check_key_type() {
  using F = typename Col<Fk>::V;
  using K = typename Col<referenced_key<Fk>()>::V;
  static_assert(std::same_as<F, K> || (std::integral<F> && std::integral<K> && sizeof(F) == sizeof(K)), "the foreign key and the referenced member must have the same type");
}
// J の主キーが a と b の 2 つだけか。
template <class J> consteval bool primary_key_is(std::meta::info a, std::meta::info b) {
  for(auto m : members<J>())
    if(find_attr(m, Attr::primary_key).has_value() != (m == a || m == b)) return false;
  return true;
}
// 多対多の中間テーブルは、2 つの FK を複合主キーにした struct。
template <std::meta::info A, std::meta::info B> consteval void check_join_table() {
  static_assert(A != B && std::meta::parent_of(A) == std::meta::parent_of(B), "many-to-many needs two different members of one join table");
  using J = [:std::meta::parent_of(A):];
  static_assert(primary_key_is<J>(A, B), "the two foreign keys must be the composite primary key of the join table");
  check_key_type<A>();
  check_key_type<B>();
}
} // namespace detail

class Db;
template <class T, class... J> class Query;

// default_ は DB の既定 (PostgreSQL は read committed、MySQL は repeatable read)。SQLite は常に serializable。
enum class Isolation { default_, read_committed, repeatable_read, serializable };
struct TxOptions {
  Isolation isolation = Isolation::default_;
  int retries = 0; // SerializationFailure のときに全体をやり直す回数
};

// upsert の指定。on_conflict<...>() の update<...>() か do_nothing() で作る。
template <class T> struct Conflict {
  std::vector<const char*> target, update; // update が空なら何もしない
};
template <class T> struct OnConflict {
  std::vector<const char*> target;
  // 衝突した行の指定した列を、挿入しようとした値で上書きする。
  template <std::meta::info... M> Conflict<T> update() const {
    static_assert(sizeof...(M) > 0, "update<>() needs at least one column");
    static_assert((std::same_as<typename Col<M>::Model, T> && ...), "update<>() columns must belong to the on_conflict<>() table");
    return {target, {Col<M>::name...}};
  }
  Conflict<T> do_nothing() const { return {target, {}}; }
};
// 衝突を判定する unique な列。MySQL はこの指定を使えず、どの unique key の衝突でも発火する。
template <std::meta::info M, std::meta::info... Ms> OnConflict<typename Col<M>::Model> on_conflict() {
  static_assert((std::same_as<typename Col<Ms>::Model, typename Col<M>::Model> && ...), "on_conflict<>() columns must belong to one table");
  return {{Col<M>::name, Col<Ms>::name...}};
}

// on_query に渡す 1 文の実行結果。bind 値は秘密情報を含みうるので持たない。
struct QueryEvent {
  std::string_view sql; // hook の中でだけ有効
  std::chrono::nanoseconds elapsed;
  std::int64_t rows; // 返した行数。行を返さない文は影響行数
  bool failed;
};

class Db {
public:
  explicit Db(std::unique_ptr<Driver> driver) : driver_(std::move(driver)) {}

  Driver& driver() { return *driver_; }
  // 再利用する prepared statement の数 (既定 64)。0 で無効。
  void set_statement_cache(std::size_t capacity) { driver_->set_statement_cache(capacity); }
  Dialect dialect() const { return driver_->dialect(); }
  bool healthy() const { return depth_ == 0 && driver_->ok() && !driver_->tx_open(); }
  bool in_transaction() const { return depth_ > 0; }
  // 実行した文ごとに呼ぶ (失敗した文も)。hook が投げた例外は捨てる。
  std::function<void(const QueryEvent&)> on_query;

  Rows run(std::string_view sql, std::span<const Value> params = {});
  Rows run(const Frag& f);
  // 行をためずに 1 行ずつ sink に渡す。文は実行済みなので、sink が投げても変更は取り消されない。
  void run_each(const Frag& f, const RowSink& sink);

  // ---- 生SQL ----
  template <class... A> Rows query(Sql sql, const A&... args) { return raw(sql.text(), args...); }
  template <class... A> Rows query(const UnsafeSql& sql, const A&... args) { return raw(sql.text, args...); }
  template <class T, class... A> std::vector<T> query_as(Sql sql, const A&... args) { return map_by_name<T>(raw(sql.text(), args...)); }

  // ---- CRUD ----
  template <class T> Query<T> from() { return Query<T>(*this); }

  // 挿入して、DB が採番・補完した値を含む行を返す。MySQL は、DEFAULT に任せた列があれば主キーで読み直す
  // (SELECT の権限が要る)。主キー自体を DEFAULT に任せた行は読み直せない。
  template <class T> T insert(T row) {
    std::vector<const char*> cols;
    std::vector<Value> values;
    insert_values(row, cols, values);
    std::string sql = insert_sql(table_name<T>, cols, 1);
    if(dialect() != Dialect::mysql) {
      Frag returning;
      returning.add(" RETURNING ").add(detail::column_list<T>(dialect()));
      returning.render(dialect(), sql, values);
      return detail::read_row<T>(run(sql, values).rows.at(0));
    }
    bool defaulted = false, has_key = false, key_known = true;
    template for(constexpr auto m : members<T>()) {
      static constexpr auto c = detail::describe(m);
      const bool omitted = !std::ranges::contains(cols, static_cast<const char*>(c.name));
      if constexpr(c.pk) has_key = true;
      if constexpr(!c.auto_inc) {
        defaulted = defaulted || omitted;
        if constexpr(c.pk) key_known = key_known && !omitted;
      }
    }
    const auto execute = [&] {
      const Rows r = run(sql, values);
      template for(constexpr auto m : members<T>()) {
        static constexpr auto c = detail::describe(m);
        if constexpr(c.auto_inc)
          if(row.[:m:] == 0) row.[:m:] = static_cast<typename[:std::meta::type_of(m):]>(r.last_id);
      }
    };
    if(!defaulted || !has_key || !key_known) {
      execute();
      return row;
    }
    // 読み直すまで、他の接続が行を変えられないようにする。
    transaction([&] {
      execute();
      Frag select;
      select.add("SELECT ").add(detail::column_list<T>(dialect())).add(" FROM ").id(table_name<T>);
      const char* separator = " WHERE ";
      template for(constexpr auto m : members<T>()) {
        static constexpr auto c = detail::describe(m);
        if constexpr(c.pk) {
          select.add(separator).id(c.name).add(" = ").val(to_value(row.[:m:]));
          separator = " AND ";
        }
      }
      row = detail::read_row<T>(run(select).rows.at(0));
    });
    return row;
  }

  // 複数行の VALUES でまとめて挿入する。全体が 1 transaction。
  template <class T> void insert_many(const std::vector<T>& rows) {
    if(rows.empty()) return;
    // MySQL の max_allowed_packet を超えないように、文字列と Blob の量でも分割する。
    constexpr std::size_t max_bytes = 4 << 20;
    transaction([&] {
      std::vector<const char*> cols, next_cols;
      std::vector<Value> values, next;
      std::size_t bytes = 0, count = 0, sql_rows = 0;
      std::string sql;
      // 1 文の行数を抑えて、同じ文を再利用する。SQLite は通信がないので小さくてよい。
      // 自己参照の FK は文の終わりに検査されるので、後の行を参照できるように bind の上限まで 1 文にする。
      const std::size_t max_rows = detail::references_self<T>() ? std::numeric_limits<std::size_t>::max() : dialect() == Dialect::sqlite ? 1 : 1000;
      const auto flush = [&] {
        if(values.empty()) return;
        if(count != sql_rows) sql = insert_sql(table_name<T>, cols, sql_rows = count);
        run(sql, values);
        values.clear();
        bytes = count = 0;
      };
      for(const auto& row : rows) {
        next_cols.clear();
        next.clear();
        insert_values(row, next_cols, next);
        if(next_cols.empty()) { // 全列を省く行は VALUES に並べられない
          flush();
          run(insert_sql(table_name<T>, next_cols, 1));
          continue;
        }
        const std::size_t size = byte_size(next);
        // 自動採番や DEFAULT で省く列が変わる行は、別の文にする。
        if(next_cols != cols) {
          flush();
          cols = next_cols;
          sql_rows = 0;
        } else if(count == max_rows || values.size() + next.size() > driver_->max_params() || bytes + size > max_bytes) {
          flush();
        }
        values.insert(values.end(), std::make_move_iterator(next.begin()), std::make_move_iterator(next.end()));
        bytes += size;
        ++count;
      }
      flush();
    });
  }

  // 挿入し、一意制約に衝突したら更新するか何もしない。
  template <class T> void upsert(const T& row, const Conflict<T>& conflict) {
    std::vector<const char*> cols;
    std::vector<Value> values;
    insert_values(row, cols, values);
    if(cols.empty()) throw Error("upsert() needs at least one value");
    std::string sql = insert_sql(table_name<T>, cols, 1);
    Frag f;
    add_on_conflict(f, table_name<T>, conflict.target, conflict.update);
    f.render(dialect(), sql, values);
    run(sql, values);
  }

  // 主キーが一致する行を上書きする。戻り値は影響行数。
  template <class T> std::int64_t save(const T& row) {
    Frag set, where;
    template for(constexpr auto m : members<T>()) {
      static constexpr auto c = detail::describe(m);
      Frag& f = c.pk ? where : set;
      f.add(f.parts.empty() ? "" : (c.pk ? " AND " : ", ")).id(c.name).add(" = ").val(to_value(row.[:m:]));
    }
    if(where.parts.empty()) throw Error("save() needs a primary_key");
    if(set.parts.empty()) return 0;
    Frag f;
    f.add("UPDATE ").id(table_name<T>).add(" SET ").add(set).add(" WHERE ").add(where);
    return run(f).affected;
  }

  // ---- relation (N+1 を避けるため IN でまとめて読む) ----
  // Fk は references() を持つメンバ。戻り値は参照先キー -> 親。
  template <std::meta::info Fk, class Child> auto parents(const std::vector<Child>& children) {
    static constexpr std::meta::info Key = detail::referenced_key<Fk>();
    detail::check_key_type<Fk>();
    using Parent = [:std::meta::parent_of(Key):];
    using K = typename Col<Key>::V;
    std::vector<K> keys;
    for(auto& c : children) {
      if constexpr(unwrap_optional<typename Col<Fk>::Field>::nullable) {
        if(c.[:Fk:]) keys.push_back(*(c.[:Fk:]));
      } else {
        keys.push_back(c.[:Fk:]);
      }
    }
    std::map<K, Parent> out;
    for_chunks(keys, [&](const std::vector<K>& chunk) {
      for(auto& p : from<Parent>().where(col<Key>.in(chunk)).all()) {
        if constexpr(unwrap_optional<typename Col<Key>::Field>::nullable)
          out.try_emplace(*(p.[:Key:]), std::move(p));
        else
          out.try_emplace(p.[:Key:], std::move(p));
      }
    });
    return out;
  }
  // 戻り値は親キー -> 子の一覧。
  template <std::meta::info Fk, class Parent> auto children(const std::vector<Parent>& parents) {
    static constexpr std::meta::info Key = detail::referenced_key<Fk>();
    detail::check_key_type<Fk>();
    using Child = typename Col<Fk>::Model;
    using K = typename Col<Key>::V;
    std::vector<K> keys;
    for(auto& p : parents) {
      if constexpr(unwrap_optional<typename Col<Key>::Field>::nullable) { // NULL のキーは子を持たない
        if(p.[:Key:]) keys.push_back(*(p.[:Key:]));
      } else {
        keys.push_back(p.[:Key:]);
      }
    }
    std::map<K, std::vector<Child>> out;
    for_chunks(keys, [&](const std::vector<K>& chunk) {
      std::vector<typename Col<Fk>::V> values(chunk.begin(), chunk.end());
      for(auto& c : from<Child>().where(col<Fk>.in(values)).all()) {
        if constexpr(unwrap_optional<typename Col<Fk>::Field>::nullable)
          out[*(c.[:Fk:])].push_back(std::move(c));
        else
          out[c.[:Fk:]].push_back(std::move(c));
      }
    });
    return out;
  }

  // ---- 多対多 (A と B は中間テーブルの 2 つの FK。A の参照先が起点) ----
  // 戻り値は起点のキー -> 相手の一覧 (順序は不定)。中間テーブルと相手を IN で読む。
  template <std::meta::info A, std::meta::info B> auto related(const std::vector<detail::Referenced<A>>& sources) {
    detail::check_join_table<A, B>();
    using K = typename Col<detail::referenced_key<A>()>::V;
    const auto links = children<A>(sources);
    std::vector<typename Col<A>::Model> all;
    for(auto& [key, rows] : links) all.insert(all.end(), rows.begin(), rows.end());
    const auto targets = parents<B>(all);
    std::map<K, std::vector<detail::Referenced<B>>> out;
    for(auto& [key, rows] : links)
      for(auto& link : rows)
        // 2 つの SELECT の間に相手が消えていれば飛ばす。
        if(auto it = targets.find(link.[:B:]); it != targets.end()) out[key].push_back(it->second);
    return out;
  }
  // 関連を追加する。すでにあれば何もしない。存在しない行との関連は ForeignKeyViolation。
  template <std::meta::info A, std::meta::info B> void connect(const detail::Referenced<A>& a, const detail::Referenced<B>& b) {
    detail::check_join_table<A, B>();
    static constexpr const char* table = table_name<typename Col<A>::Model>;
    const std::vector<const char*> cols{Col<A>::name, Col<B>::name};
    std::string sql = insert_sql(table, cols, 1);
    std::vector<Value> values{to_value(a.[:detail::referenced_key<A>():]), to_value(b.[:detail::referenced_key<B>():])};
    Frag f;
    add_on_conflict(f, table, cols, {});
    f.render(dialect(), sql, values);
    run(sql, values);
  }
  // 関連を削除する。戻り値は削除した行数 (関連がなければ 0)。両側の行は残る。
  template <std::meta::info A, std::meta::info B> std::int64_t disconnect(const detail::Referenced<A>& a, const detail::Referenced<B>& b) {
    detail::check_join_table<A, B>();
    Frag f;
    f.add("DELETE FROM ").id(table_name<typename Col<A>::Model>);
    f.add(" WHERE ").id(Col<A>::name).add(" = ").val(to_value(a.[:detail::referenced_key<A>():]));
    f.add(" AND ").id(Col<B>::name).add(" = ").val(to_value(b.[:detail::referenced_key<B>():]));
    return run(f).affected;
  }

  // ---- nested write ----
  // 親を挿入し、子の Fk に親のキーを入れて (元の値は上書き) 挿入する。全体が 1 transaction。
  // 採番 id を返すため、子は 1 行ずつ挿入する。
  template <std::meta::info Fk> auto create_with(const detail::Referenced<Fk>& parent, std::vector<typename Col<Fk>::Model> children) {
    static constexpr std::meta::info Key = detail::referenced_key<Fk>();
    detail::check_key_type<Fk>();
    std::pair<detail::Referenced<Fk>, std::vector<typename Col<Fk>::Model>> out;
    transaction([&] {
      out.first = insert(parent);
      // MySQL は DB が補完したキーを返せない。NULL のまま子を入れると親のない行になる。
      if constexpr(unwrap_optional<typename Col<Key>::Field>::nullable) {
        if(!out.first.[:Key:]) throw Error("create_with: the referenced key of the parent is NULL");
      }
      out.second.clear();
      for(auto child : children) {
        if constexpr(unwrap_optional<typename Col<Key>::Field>::nullable)
          child.[:Fk:] = *(out.first.[:Key:]);
        else
          child.[:Fk:] = out.first.[:Key:];
        out.second.push_back(insert(std::move(child)));
      }
    });
    return out;
  }

  // ---- transaction (入れ子は SAVEPOINT)。例外で rollback ----
  template <class F> void transaction(F&& body) { transaction(TxOptions{}, body); }
  // retries を指定すると body は複数回実行される。isolation と retries は一番外側でだけ指定できる。
  template <class F> void transaction(const TxOptions& options, F&& body) {
    if(depth_ > 0 && (options.isolation != Isolation::default_ || options.retries != 0)) throw Error("isolation/retries can only be set on the outermost transaction");
    for(int attempt = 1;; ++attempt) {
      try {
        begin(options.isolation);
        try {
          body();
          commit();
        } catch(...) {
          rollback();
          throw;
        }
        return;
      } catch(const SerializationFailure&) {
        if(attempt > options.retries || depth_ != 0) throw;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(attempt * 5));
    }
  }

  // 1 文の実行時間の上限。0 で解除。超えた文は Error になる。transaction の外で呼ぶ。
  void set_statement_timeout(std::chrono::milliseconds timeout);

private:
  friend class Pool;
  Rows exec(std::string_view sql, std::span<const Value> params, const RowSink* sink = nullptr);
  std::string savepoint() const { return "orm_sp_" + std::to_string(depth_); }
  void begin(Isolation isolation);
  void commit();
  void rollback();

  // INSERT する列と値。0 の自動採番と、DEFAULT を持つ列の nullopt は省く。
  template <class T> static void insert_values(const T& row, std::vector<const char*>& cols, std::vector<Value>& values) {
    template for(constexpr auto m : members<T>()) {
      using F = [:std::meta::type_of(m):];
      static constexpr auto c = detail::describe(m);
      bool omit = false;
      if constexpr(c.auto_inc) omit = row.[:m:] == 0;
      if constexpr(unwrap_optional<F>::nullable) omit = omit || (c.def[0] != '\0' && !row.[:m:]);
      if(!omit) {
        cols.push_back(c.name);
        values.push_back(to_value(row.[:m:]));
      }
    }
  }
  // rows 行分の INSERT。cols が空なら全列が DEFAULT の 1 行。
  std::string insert_sql(const char* table, const std::vector<const char*>& cols, std::size_t rows) const;
  static std::size_t byte_size(const std::vector<Value>& values);
  void add_on_conflict(Frag& f, const char* table, const std::vector<const char*>& target, const std::vector<const char*>& update) const;

  template <class... A> Rows raw(std::string_view sql, const A&... args) {
    const std::vector<Value> params{make_value(args)...};
    return run(sql, params);
  }
  template <class A> static Value make_value(const A& a) {
    if constexpr(std::convertible_to<const A&, std::string_view>)
      return std::string(std::string_view(a));
    else if constexpr(std::same_as<A, std::nullptr_t>)
      return std::monostate{};
    else if constexpr(std::unsigned_integral<A>) // 列にはできないが bind はできる
      return static_cast<std::int64_t>(a);
    else
      return to_value(a);
  }
  template <class T> static std::vector<T> map_by_name(const Rows& r) {
    std::vector<T> out(r.rows.size());
    template for(constexpr auto m : members<T>()) {
      using F = [:std::meta::type_of(m):];
      static constexpr const char* name = column_name_of(m);
      auto it = std::ranges::find(r.columns, std::string_view(name));
      if(it == r.columns.end()) throw Error(std::string("query_as: missing column ") + name);
      const auto i = static_cast<std::size_t>(it - r.columns.begin());
      for(std::size_t n = 0; n < r.rows.size(); ++n) out[n].[:m:] = from_value<F>(r.rows[n][i]);
    }
    return out;
  }
  // bind 変数の上限を超えないように分割する。
  template <class K, class F> static void for_chunks(std::vector<K>& keys, F&& f) {
    std::ranges::sort(keys);
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    for(std::size_t i = 0; i < keys.size(); i += 500) {
      const auto end = std::min(keys.size(), i + 500);
      f(std::vector<K>(keys.begin() + i, keys.begin() + end));
    }
  }

  std::unique_ptr<Driver> driver_;
  int depth_ = 0;
  std::chrono::milliseconds timeout_{0};
};

} // namespace orm

#include "orm/pool.hpp"
#include "orm/query.hpp"
