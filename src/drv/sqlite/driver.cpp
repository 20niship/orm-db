#include "drv/sqlite/driver.hpp"

namespace orm {

SqliteDriver::SqliteDriver(const std::string& path) {
  // 1 つの接続は同時に 1 スレッドだけが使う (Driver の約束) ので、SQLite の mutex は使わない。
  if(sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, nullptr) != SQLITE_OK) {
    const std::string msg = db_ ? sqlite3_errmsg(db_) : "out of memory";
    sqlite3_close(db_);
    throw ConnectionError("sqlite open: " + msg);
  }
  sqlite3_busy_timeout(db_, 5000);
  // constructor が例外を投げると destructor は呼ばれないので、ここで閉じる。
  try {
    exec("PRAGMA foreign_keys = ON");
    exec("PRAGMA journal_mode = WAL");
  } catch(...) {
    sqlite3_close_v2(db_);
    throw;
  }
}

SqliteDriver::~SqliteDriver() {
  cache_.clear();
  sqlite3_close_v2(db_);
}

void SqliteDriver::set_statement_timeout(std::chrono::milliseconds timeout) {
  timeout_ = timeout;
  if(timeout.count() == 0) {
    sqlite3_progress_handler(db_, 0, nullptr, nullptr);
    return;
  }
  // 1000 命令ごとに期限を調べる。lock 待ち (busy_timeout) の時間は中断できない。
  sqlite3_progress_handler(db_, 1000, [](void* self) -> int { return std::chrono::steady_clock::now() > static_cast<SqliteDriver*>(self)->deadline_; }, this);
}

void SqliteDriver::check(int rc) const {
  if(rc != SQLITE_OK) fail();
}

[[noreturn]] void SqliteDriver::fail() const {
  const std::string msg = std::string("sqlite: ") + sqlite3_errmsg(db_);
  switch(sqlite3_extended_errcode(db_)) {
    case SQLITE_CONSTRAINT_UNIQUE:
    case SQLITE_CONSTRAINT_PRIMARYKEY:
    case SQLITE_CONSTRAINT_ROWID: throw UniqueViolation(msg);
    case SQLITE_CONSTRAINT_FOREIGNKEY: throw ForeignKeyViolation(msg);
    case SQLITE_CONSTRAINT_TRIGGER: // ON DELETE RESTRICT は trigger として実装されている
      if(msg.ends_with("FOREIGN KEY constraint failed")) throw ForeignKeyViolation(msg);
      break;
  }
  const int primary = sqlite3_errcode(db_) & 0xff;
  if(primary == SQLITE_BUSY || primary == SQLITE_LOCKED) throw SerializationFailure(msg);
  throw Error(msg);
}

SqliteDriver::Stmt SqliteDriver::prepare(std::string_view sql, unsigned flags) {
  // SQLite は NUL より後ろを読まないので、黙って切り詰めないように拒否する。
  if(sql.find('\0') != std::string_view::npos) throw Error("sqlite: SQL cannot contain NUL");
  sqlite3_stmt* raw = nullptr;
  const char* tail = nullptr;
  check(sqlite3_prepare_v3(db_, sql.data(), detail::int_length(sql.size()), flags, &raw, &tail));
  Stmt st(raw);
  if(!raw) throw Error("sqlite: empty statement");
  // 2 文目 (stacked query) は黙って捨てず拒否する。
  sqlite3_stmt* next = nullptr;
  const int rc_tail = sqlite3_prepare_v2(db_, tail, static_cast<int>(sql.data() + sql.size() - tail), &next, nullptr);
  const Stmt extra(next);
  if(rc_tail != SQLITE_OK || next) throw Error("sqlite: only one statement per call");
  return st;
}

Rows SqliteDriver::exec(std::string_view sql, std::span<const Value> params) {
  std::vector<std::vector<Value>> rows;
  Rows out = exec_each(sql, params, [&](std::vector<Value>& row) { rows.push_back(std::move(row)); });
  out.rows = std::move(rows);
  return out;
}

Rows SqliteDriver::exec_each(std::string_view sql, std::span<const Value> params, const RowSink& sink) {
  const bool cached = !params.empty() && cache_.accepts(sql);
  // 再利用する statement は、read lock と bind した値を残さずに戻す。
  struct Lease {
    detail::StmtCache<Stmt>& cache;
    std::string_view sql;
    bool cached;
    Stmt st;
    ~Lease() {
      if(!st) return;
      sqlite3_reset(st.get());
      sqlite3_clear_bindings(st.get());
      if(cached) cache.give_back(sql, std::move(st));
    }
  } lease{cache_, sql, cached, nullptr};
  if(cached)
    if(auto found = cache_.take(sql)) lease.st = std::move(*found);
  if(!lease.st) lease.st = prepare(sql, cached ? SQLITE_PREPARE_PERSISTENT : 0);
  sqlite3_stmt* const raw = lease.st.get();
  if(sqlite3_bind_parameter_count(raw) != static_cast<int>(params.size())) throw Error("sqlite: parameter count mismatch");

  for(int i = 0; i < detail::int_length(params.size()); ++i) {
    const Value& v = params[i];
    int rc;
    if(auto* n = std::get_if<std::int64_t>(&v))
      rc = sqlite3_bind_int64(raw, i + 1, *n);
    else if(auto* x = std::get_if<Scaled>(&v))
      rc = sqlite3_bind_int64(raw, i + 1, x->value);
    else if(auto* d = std::get_if<double>(&v))
      rc = sqlite3_bind_double(raw, i + 1, *d);
    else if(auto* s = std::get_if<std::string>(&v))
      rc = sqlite3_bind_text64(raw, i + 1, s->data(), s->size(), SQLITE_TRANSIENT, SQLITE_UTF8);
    else if(auto* b = std::get_if<Blob>(&v))
      rc = b->empty() ? sqlite3_bind_zeroblob(raw, i + 1, 0) : sqlite3_bind_blob64(raw, i + 1, b->data(), b->size(), SQLITE_TRANSIENT);
    else
      rc = sqlite3_bind_null(raw, i + 1);
    check(rc);
  }

  if(timeout_.count() != 0) deadline_ = std::chrono::steady_clock::now() + timeout_;
  Rows out;
  const auto before = sqlite3_total_changes64(db_);
  // schema が変わった statement は最初の step で prepare し直されるので、列はその後で読む。
  int rc = sqlite3_step(raw);
  const int n = sqlite3_column_count(raw);
  for(int i = 0; i < n; ++i) out.columns.emplace_back(sqlite3_column_name(raw, i));
  std::vector<Value> row;
  for(; rc == SQLITE_ROW; rc = sqlite3_step(raw)) {
    row.clear();
    row.reserve(static_cast<std::size_t>(n));
    for(int i = 0; i < n; ++i) {
      switch(sqlite3_column_type(raw, i)) {
        case SQLITE_INTEGER: row.emplace_back(std::int64_t{sqlite3_column_int64(raw, i)}); break;
        case SQLITE_FLOAT: row.emplace_back(sqlite3_column_double(raw, i)); break;
        case SQLITE_TEXT: {
          auto* p = reinterpret_cast<const char*>(sqlite3_column_text(raw, i));
          row.emplace_back(std::string(p, sqlite3_column_bytes(raw, i)));
          break;
        }
        case SQLITE_BLOB: {
          auto* p = static_cast<const std::byte*>(sqlite3_column_blob(raw, i));
          row.emplace_back(Blob(p, p + sqlite3_column_bytes(raw, i)));
          break;
        }
        default: row.emplace_back(std::monostate{});
      }
    }
    if(timeout_.count() == 0) {
      sink(row);
      continue;
    }
    // sink の時間は timeout に含めない。sink の中の実行が書き換えた期限も戻す。
    const auto deadline = deadline_;
    const auto start = std::chrono::steady_clock::now();
    sink(row);
    deadline_ = deadline + (std::chrono::steady_clock::now() - start);
  }
  if(rc != SQLITE_DONE) check(rc);
  out.affected = sqlite3_total_changes64(db_) == before ? 0 : sqlite3_changes64(db_);
  out.last_id = sqlite3_last_insert_rowid(db_);
  return out;
}

std::unique_ptr<Driver> sqlite(const std::string& path) {
  return std::make_unique<SqliteDriver>(path);
}

} // namespace orm
