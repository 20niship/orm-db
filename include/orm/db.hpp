// 型付きクエリ、CRUD、relation、transaction、生SQL、接続プール。
#pragma once
#include <algorithm>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>

#include "schema.hpp"

namespace orm {

// SQL 断片。識別子は方言ごとに quote し、値は必ず bind する。
struct Ident {
  std::string name;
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
  Frag& val(Value v) {
    parts.emplace_back(std::move(v));
    return *this;
  }
  Frag& add(const Frag& f) {
    parts.insert(parts.end(), f.parts.begin(), f.parts.end());
    return *this;
  }
  void render(Dialect d, std::string& sql, std::vector<Value>& params) const {
    for(auto& p : parts) {
      if(auto* s = std::get_if<std::string>(&p))
        sql += *s;
      else if(auto* i = std::get_if<Ident>(&p))
        sql += quote_ident(d, i->name);
      else
        sql += '?', params.push_back(std::get<Value>(p));
    }
  }
};

// T のテーブルにだけ使える条件式。別テーブルの列を where に渡すとコンパイルエラー。
template <class T> struct Expr {
  Frag f;
  friend Expr operator&&(const Expr& a, const Expr& b) { return join(a, " AND ", b); }
  friend Expr operator||(const Expr& a, const Expr& b) { return join(a, " OR ", b); }
  friend Expr operator!(const Expr& a) {
    Expr r;
    r.f.add("(NOT ").add(a.f).add(")");
    return r;
  }
  static Expr join(const Expr& a, const char* op, const Expr& b) {
    Expr r;
    r.f.add("(").add(a.f).add(op).add(b.f).add(")");
    return r;
  }
};

template <class T> struct Order {
  std::string column;
  bool desc;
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

  static Expr<Model> cmp(const char* op, const V& v) {
    Expr<Model> e;
    e.f.id(name).add(op).val(to_value(v));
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
    e.f.id(name).add(" IN (");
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
    Expr<Model> e;
    e.f.id(name).add(" IS NULL");
    return e;
  }
  Order<Model> asc() const { return {name, false}; }
  Order<Model> desc() const { return {name, true}; }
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

namespace detail {
template <class T> Frag column_list() {
  Frag f;
  bool first = true;
  template for(constexpr auto m : members<T>()) {
    static constexpr const char* n = column_name_of(m);
    f.add(first ? "" : ", ").id(n);
    first = false;
  }
  return f;
}
template <class T> T read_row(const std::vector<Value>& row) {
  T out{};
  std::size_t i = 0;
  template for(constexpr auto m : members<T>()) {
    using F = [:std::meta::type_of(m):];
    out.[:m:] = from_value<F>(row.at(i++));
  }
  return out;
}
} // namespace detail

class Db;

template <class T> class Query {
public:
  explicit Query(Db& db) : db_(db) {}
  Query& where(const Expr<T>& e) {
    where_ = where_ ? (*where_ && e) : e;
    return *this;
  }
  Query& order_by(Order<T> o) {
    order_.push_back(std::move(o));
    return *this;
  }
  Query& limit(std::int64_t n) {
    limit_ = non_negative(n);
    return *this;
  }
  Query& offset(std::int64_t n) {
    offset_ = non_negative(n);
    return *this;
  }
  // where なしの update/remove は .all() を明示しないと失敗する。
  Query& all_rows() {
    all_ = true;
    return *this;
  }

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
  void add_where(Frag& f) const {
    if(where_) f.add(" WHERE ").add(where_->f);
  }
  void require_where() const {
    if(!where_ && !all_) throw Error("update/remove without where(); call all_rows() if intended");
    // order_by/limit を無視して全件書き換えるのを防ぐ。
    if(limit_ || offset_ || !order_.empty()) throw Error("update/remove does not support order_by/limit/offset");
  }
  Db& db_;
  std::optional<Expr<T>> where_;
  std::vector<Order<T>> order_;
  std::optional<std::int64_t> limit_, offset_;
  bool all_ = false;
};

class Db {
public:
  explicit Db(std::unique_ptr<Driver> driver) : driver_(std::move(driver)) {}

  Driver& driver() { return *driver_; }
  Dialect dialect() const { return driver_->dialect(); }
  bool healthy() const { return depth_ == 0 && driver_->ok(); }
  bool in_transaction() const { return depth_ > 0; }
  // SQL 文だけを渡す。bind 値は秘密情報を含みうるので渡さない。
  std::function<void(std::string_view)> log;

  Rows run(std::string_view sql, std::span<const Value> params = {}) {
    if(log) log(sql);
    return driver_->exec(sql, params);
  }
  Rows run(const Frag& f) {
    std::string sql;
    std::vector<Value> params;
    f.render(dialect(), sql, params);
    return run(sql, params);
  }

  // ---- 生SQL ----
  template <class... A> Rows query(Sql sql, const A&... args) { return raw(sql.text(), args...); }
  template <class... A> Rows query(const UnsafeSql& sql, const A&... args) { return raw(sql.text, args...); }
  template <class T, class... A> std::vector<T> query_as(Sql sql, const A&... args) { return map_by_name<T>(raw(sql.text(), args...)); }

  // ---- CRUD ----
  template <class T> Query<T> from() { return Query<T>(*this); }

  // 挿入して、DB が採番・補完した値を含む行を返す (MySQL は自動採番 id のみ補完)。
  template <class T> T insert(T row) {
    Frag cols, vals;
    bool first = true, id_omitted = false;
    template for(constexpr auto m : members<T>()) {
      using F = [:std::meta::type_of(m):];
      static constexpr auto c = detail::describe(m);
      bool omit = false;
      if constexpr(c.auto_inc) omit = id_omitted = row.[:m:] == 0;
      if constexpr(unwrap_optional<F>::nullable) omit = omit || (c.def[0] != '\0' && !row.[:m:]);
      if(!omit) {
        cols.add(first ? "" : ", ").id(c.name);
        vals.add(first ? "" : ", ").val(to_value(row.[:m:]));
        first = false;
      }
    }
    Frag f;
    f.add("INSERT INTO ").id(table_name<T>);
    if(first)
      f.add(dialect() == Dialect::mysql ? " () VALUES ()" : " DEFAULT VALUES");
    else
      f.add(" (").add(cols).add(") VALUES (").add(vals).add(")");
    if(dialect() == Dialect::mysql) {
      Rows r = run(f);
      template for(constexpr auto m : members<T>()) {
        static constexpr auto c = detail::describe(m);
        if constexpr(c.auto_inc)
          if(id_omitted) row.[:m:] = static_cast<typename[:std::meta::type_of(m):]>(r.last_id);
      }
      return row;
    }
    f.add(" RETURNING ").add(detail::column_list<T>());
    return detail::read_row<T>(run(f).rows.at(0));
  }

  template <class T> void insert_many(const std::vector<T>& rows) {
    transaction([&] {
      for(auto& r : rows) insert(r);
    });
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
    static constexpr std::meta::info Key = find_attr(Fk, Attr::references)->target;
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
      for(auto& p : from<Parent>().where(col<Key>.in(chunk)).all()) out.emplace(p.[:Key:], p);
    });
    return out;
  }
  // 戻り値は親キー -> 子の一覧。
  template <std::meta::info Fk, class Parent> auto children(const std::vector<Parent>& parents) {
    static constexpr std::meta::info Key = find_attr(Fk, Attr::references)->target;
    using Child = typename Col<Fk>::Model;
    using K = typename Col<Key>::V;
    std::vector<K> keys;
    for(auto& p : parents) keys.push_back(p.[:Key:]);
    std::map<K, std::vector<Child>> out;
    for_chunks(keys, [&](const std::vector<K>& chunk) {
      std::vector<typename Col<Fk>::V> values(chunk.begin(), chunk.end());
      for(auto& c : from<Child>().where(col<Fk>.in(values)).all()) {
        if constexpr(unwrap_optional<typename Col<Fk>::Field>::nullable)
          out[*(c.[:Fk:])].push_back(c);
        else
          out[c.[:Fk:]].push_back(c);
      }
    });
    return out;
  }

  // ---- transaction (入れ子は SAVEPOINT)。例外で rollback ----
  template <class F> void transaction(F&& body) {
    const std::string sp = "orm_sp_" + std::to_string(depth_);
    const bool outer = depth_ == 0;
    run(outer ? (dialect() == Dialect::sqlite ? "BEGIN IMMEDIATE" : "BEGIN") : "SAVEPOINT " + sp);
    ++depth_;
    try {
      body();
      run(outer ? std::string("COMMIT") : "RELEASE SAVEPOINT " + sp);
      --depth_;
    } catch(...) {
      --depth_;
      try {
        run(outer ? std::string("ROLLBACK") : "ROLLBACK TO SAVEPOINT " + sp);
        if(!outer) run("RELEASE SAVEPOINT " + sp);
      } catch(const Error&) {
        // 元の例外を優先する。壊れた接続は Pool が破棄する。
        if(outer) ++depth_;
      }
      throw;
    }
  }

private:
  template <class... A> Rows raw(std::string_view sql, const A&... args) {
    const std::vector<Value> params{make_value(args)...};
    return run(sql, params);
  }
  template <class A> static Value make_value(const A& a) {
    if constexpr(std::convertible_to<const A&, std::string_view>)
      return std::string(std::string_view(a));
    else if constexpr(std::same_as<A, std::nullptr_t>)
      return std::monostate{};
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
};

template <class T> std::vector<T> Query<T>::all() {
  Frag f;
  f.add("SELECT ").add(detail::column_list<T>()).add(" FROM ").id(table_name<T>);
  add_where(f);
  for(std::size_t i = 0; i < order_.size(); ++i) f.add(i ? ", " : " ORDER BY ").id(order_[i].column).add(order_[i].desc ? " DESC" : " ASC");
  if(limit_)
    f.add(" LIMIT ").val(*limit_);
  else if(offset_ && db_.dialect() == Dialect::sqlite)
    f.add(" LIMIT -1");
  else if(offset_ && db_.dialect() == Dialect::mysql)
    f.add(" LIMIT 18446744073709551615");
  if(offset_) f.add(" OFFSET ").val(*offset_);
  std::vector<T> out;
  for(auto& row : db_.run(f).rows) out.push_back(detail::read_row<T>(row));
  return out;
}

template <class T> std::optional<T> Query<T>::first() {
  auto saved = limit_;
  limit_ = 1;
  auto rows = all();
  limit_ = saved;
  if(rows.empty()) return std::nullopt;
  return std::move(rows.front());
}

template <class T> std::int64_t Query<T>::count() {
  Frag f;
  f.add("SELECT COUNT(*) FROM ").id(table_name<T>);
  add_where(f);
  return from_value<std::int64_t>(db_.run(f).rows.at(0).at(0));
}

template <class T> template <class... A> std::int64_t Query<T>::update(const A&... assigns) {
  static_assert(sizeof...(A) > 0 && (std::same_as<A, Assign<T>> && ...), "update() takes col<...>.set(value)");
  require_where();
  Frag f;
  f.add("UPDATE ").id(table_name<T>).add(" SET ");
  bool first = true;
  ((f.add(first ? "" : ", ").id(assigns.column).add(" = ").val(assigns.value), first = false), ...);
  add_where(f);
  return db_.run(f).affected;
}

template <class T> std::int64_t Query<T>::remove() {
  require_where();
  Frag f;
  f.add("DELETE FROM ").id(table_name<T>);
  add_where(f);
  return db_.run(f).affected;
}

// 固定上限の接続プール。Handle の破棄で返却し、壊れた接続は捨てる。Pool は Handle より長生きさせる。
class Pool {
public:
  using Factory = std::function<std::unique_ptr<Driver>()>;
  struct Return {
    Pool* pool;
    void operator()(Db* db) const { pool->release(db); }
  };
  using Handle = std::unique_ptr<Db, Return>;

  Pool(Factory factory, std::size_t max) : factory_(std::move(factory)), max_(max) {}

  Handle acquire() {
    std::unique_lock lock(mutex_);
    ready_.wait(lock, [&] { return !idle_.empty() || open_ < max_; });
    if(!idle_.empty()) {
      auto db = std::move(idle_.back());
      idle_.pop_back();
      return Handle(db.release(), Return{this});
    }
    ++open_;
    lock.unlock();
    try {
      return Handle(new Db(factory_()), Return{this});
    } catch(...) {
      lock.lock();
      --open_;
      ready_.notify_one();
      throw;
    }
  }

private:
  void release(Db* raw) {
    std::unique_ptr<Db> db(raw);
    std::lock_guard lock(mutex_);
    if(db->healthy()) {
      db->log = nullptr;
      idle_.push_back(std::move(db));
    } else {
      --open_;
    }
    ready_.notify_one();
  }
  Factory factory_;
  std::size_t max_, open_ = 0;
  std::vector<std::unique_ptr<Db>> idle_;
  std::mutex mutex_;
  std::condition_variable ready_;
};

} // namespace orm
