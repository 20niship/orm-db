#include "orm/db.hpp"

namespace orm {

Frag detail::select_sql(const char* table, const Frag& list, const QueryState& s, Dialect d) {
  Frag f;
  f.add(s.distinct ? "SELECT DISTINCT " : "SELECT ").add(list).add(" FROM ").id(table).add(s.joins);
  if(s.where) f.add(" WHERE ").add(*s.where);
  if(!s.group.parts.empty()) f.add(" GROUP BY ").add(s.group);
  if(s.having) f.add(" HAVING ").add(*s.having);
  for(std::size_t i = 0; i < s.order.size(); ++i) f.add(i ? ", " : " ORDER BY ").add(s.order[i]);
  if(s.limit)
    // 値を bind すると SQLite は実行のたびに prepare し直すので、SQL に直接書く (負でない整数)。
    f.add(" LIMIT " + std::to_string(*s.limit));
  else if(s.offset && d == Dialect::sqlite)
    f.add(" LIMIT -1");
  else if(s.offset && d == Dialect::mysql)
    f.add(" LIMIT 18446744073709551615");
  if(s.offset) f.add(" OFFSET ").val(*s.offset);
  if(s.for_update && d != Dialect::sqlite) f.add(" FOR UPDATE");
  return f;
}

void Frag::render(Dialect d, std::string& sql, std::vector<Value>& params) const {
  for(auto& p : parts) {
    if(auto* s = std::get_if<std::string>(&p))
      sql += *s;
    else if(auto* i = std::get_if<Ident>(&p))
      sql += (i->table.empty() ? "" : quote_ident(d, i->table) + '.') + quote_ident(d, i->name);
    else
      sql += '?', params.push_back(std::get<Value>(p));
  }
}

Rows Db::run(std::string_view sql, std::span<const Value> params) {
  // DB が勝手に rollback した後の文は autocommit になるので、実行しない。
  if(depth_ > 0 && !driver_->tx_active()) throw Error("the transaction was already rolled back by the database");
  return exec(sql, params);
}

void Db::begin(Isolation isolation) {
  if(depth_ > 0) {
    run("SAVEPOINT " + savepoint());
  } else {
    static constexpr const char* levels[] = {"", "READ COMMITTED", "REPEATABLE READ", "SERIALIZABLE"};
    const std::string level = levels[static_cast<int>(isolation)];
    if(dialect() == Dialect::sqlite) {
      run("BEGIN IMMEDIATE");
    } else if(dialect() == Dialect::postgres) {
      run(level.empty() ? "BEGIN" : "BEGIN ISOLATION LEVEL " + level);
    } else {
      if(!level.empty()) run("SET TRANSACTION ISOLATION LEVEL " + level); // 次の transaction だけに効く
      run("BEGIN");
    }
  }
  ++depth_;
}

void Db::commit() {
  run(depth_ == 1 ? std::string("COMMIT") : "RELEASE SAVEPOINT orm_sp_" + std::to_string(depth_ - 1));
  --depth_;
}

void Db::rollback() {
  const bool outer = --depth_ == 0;
  try {
    exec(outer ? std::string("ROLLBACK") : "ROLLBACK TO SAVEPOINT " + savepoint(), {});
    if(!outer) exec("RELEASE SAVEPOINT " + savepoint(), {});
  } catch(const Error&) {
    // 元の例外を優先する。壊れた接続は Pool が破棄する。DB が rollback 済みなら失敗してよい。
    if(outer && driver_->tx_active()) ++depth_;
  }
}

void Db::set_statement_timeout(std::chrono::milliseconds timeout) {
  if(timeout.count() < 0) throw Error("statement timeout must not be negative");
  // PostgreSQL の SET は rollback で戻るので、transaction の中では変えない。
  if(depth_ > 0) throw Error("set_statement_timeout() cannot be called inside a transaction");
  driver_->set_statement_timeout(timeout);
  timeout_ = timeout;
}

void Db::run_each(const Frag& f, const RowSink& sink) {
  std::string sql;
  std::vector<Value> params;
  f.render(dialect(), sql, params);
  if(depth_ > 0 && !driver_->tx_active()) throw Error("the transaction was already rolled back by the database");
  exec(sql, params, &sink);
}

Rows Db::exec(std::string_view sql, std::span<const Value> params, const RowSink* sink) {
  if(!on_query) return sink ? driver_->exec_each(sql, params, *sink) : driver_->exec(sql, params);
  const auto start = std::chrono::steady_clock::now();
  // hook の例外を外へ出すと、実行済みの文や COMMIT が失敗に見えてしまう。
  const auto report = [&](std::int64_t rows, bool failed) noexcept {
    try {
      on_query({sql, std::chrono::steady_clock::now() - start, rows, failed});
    } catch(...) {
    }
  };
  Rows out;
  std::int64_t count = 0;
  bool sink_failed = false; // 文は成功し、行を受け取る側が投げた
  try {
    if(sink)
      out = driver_->exec_each(sql, params, [&](std::vector<Value>& row) {
        ++count;
        try {
          (*sink)(row);
        } catch(...) {
          sink_failed = true;
          throw;
        }
      });
    else
      out = driver_->exec(sql, params);
  } catch(...) {
    report(sink_failed ? count : 0, !sink_failed);
    throw;
  }
  report(out.columns.empty() ? out.affected : (sink ? count : static_cast<std::int64_t>(out.rows.size())), false);
  return out;
}

Rows Db::run(const Frag& f) {
  std::string sql;
  std::vector<Value> params;
  f.render(dialect(), sql, params);
  return run(sql, params);
}

// 値の数だけ Frag を作ると bulk insert で遅いので、文字列を直接組み立てる。
std::string Db::insert_sql(const char* table, const std::vector<const char*>& cols, std::size_t rows) const {
  const Dialect d = dialect();
  std::string sql = "INSERT INTO " + quote_ident(d, table);
  if(cols.empty()) return sql + (d == Dialect::mysql ? " () VALUES ()" : " DEFAULT VALUES");
  std::string row = "(";
  for(std::size_t i = 0; i < cols.size(); ++i) {
    sql += (i ? ", " : " (") + quote_ident(d, cols[i]);
    row += i ? ", ?" : "?";
  }
  row += ')';
  sql += ") VALUES ";
  sql.reserve(sql.size() + rows * (row.size() + 2));
  for(std::size_t i = 0; i < rows; ++i) {
    if(i) sql += ", ";
    sql += row;
  }
  return sql;
}

std::size_t Db::byte_size(const std::vector<Value>& values) {
  std::size_t n = 0;
  for(auto& v : values) {
    if(auto* s = std::get_if<std::string>(&v))
      n += s->size();
    else if(auto* b = std::get_if<Blob>(&v))
      n += b->size();
    else
      n += sizeof(std::int64_t);
  }
  return n;
}

void Db::add_on_conflict(Frag& f, const char* table, const std::vector<const char*>& target, const std::vector<const char*>& update) const {
  if(dialect() != Dialect::mysql) {
    for(std::size_t i = 0; i < target.size(); ++i) f.add(i ? ", " : " ON CONFLICT (").id(target[i]);
    f.add(update.empty() ? ") DO NOTHING" : ") DO UPDATE SET ");
    for(std::size_t i = 0; i < update.size(); ++i) f.add(i ? ", " : "").id(update[i]).add(" = excluded.").id(update[i]);
    return;
  }
  if(update.empty()) { // INSERT IGNORE は他のエラーも無視するので使わない。
    f.add(" ON DUPLICATE KEY UPDATE ").id(target.at(0)).add(" = ").id(target.at(0));
    return;
  }
  const bool alias = driver_->upsert_row_alias();
  const std::string row = std::string(table) == "orm_new" ? "orm_new_row" : "orm_new";
  if(alias) f.add(" AS ").id(row);
  f.add(" ON DUPLICATE KEY UPDATE ");
  for(std::size_t i = 0; i < update.size(); ++i) {
    f.add(i ? ", " : "").id(update[i]).add(" = ");
    if(alias)
      f.id(row).add(".").id(update[i]);
    else
      f.add("VALUES(").id(update[i]).add(")");
  }
}

} // namespace orm
