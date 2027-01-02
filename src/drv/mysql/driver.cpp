#include "drv/mysql/driver.hpp"

#include <errmsg.h>

#include <cstdlib>
#include <format>

namespace orm {

namespace {
MYSQL* init() {
  // mysql_init() が暗黙に行う library の初期化は thread safe でないので、先に 1 回だけ行う。
  static const int library = mysql_library_init(0, nullptr, nullptr);
  return library ? nullptr : mysql_init(nullptr);
}

// サーバーのエラー文のうち、値を含むものは定型文にする。末尾の列名・key 名は残す。
std::string redact(const char* msg, unsigned code) {
  const std::string_view text = msg;
  const auto suffix = [&](std::string_view marker) {
    const auto p = text.rfind(marker);
    return p == text.npos ? std::string() : std::string(text.substr(p));
  };
  switch(code) {
    case 1062:
    case 1586: return "duplicate entry" + suffix(" for key ");
    case 1292:
    case 1366:
    case 1367:
    case 1411:
    case 1525:
    case 1690:
    case 1761: return "invalid data (errno " + std::to_string(code) + ")" + suffix(" for column ");
    default: return std::string(text);
  }
}
} // namespace

MysqlDriver::MysqlDriver(const MysqlConfig& c) : conn_(init()) {
  if(!conn_) throw Error("mysql: out of memory");
  const unsigned timeout = 10;
  mysql_options(conn_, MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
  mysql_options(conn_, MYSQL_SET_CHARSET_NAME, "utf8mb4");
  if(!c.ssl_ca.empty()) {
    // mysql_ssl_set は MySQL 8.3 以降の libmysqlclient にないので使わない。
    mysql_options(conn_, MYSQL_OPT_SSL_CA, c.ssl_ca.c_str());
#ifdef MARIADB_BASE_VERSION
    const my_bool verify = 1;
    mysql_options(conn_, MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &verify);
#else
    const unsigned mode = SSL_MODE_VERIFY_IDENTITY;
    mysql_options(conn_, MYSQL_OPT_SSL_MODE, &mode);
#endif
  }
  // CLIENT_MULTI_STATEMENTS は付けない (stacked query 不可)。FOUND_ROWS は他 DB と affected を揃える。
  if(!mysql_real_connect(conn_, c.host.c_str(), c.user.c_str(), c.password.c_str(), c.database.c_str(), c.port, c.unix_socket.empty() ? nullptr : c.unix_socket.c_str(), CLIENT_FOUND_ROWS)) {
    const std::string msg = mysql_error(conn_);
    mysql_close(conn_);
    throw ConnectionError("mysql connect: " + msg);
  }
  mariadb_ = std::string_view(mysql_get_server_info(conn_)).contains("MariaDB");
  // 識別子の quote と文字列の解釈をサーバー設定に依存させない。
  // constructor が例外を投げると destructor は呼ばれないので、ここで閉じる。
  try {
    exec("SET SESSION sql_mode = 'STRICT_ALL_TABLES,NO_ENGINE_SUBSTITUTION'");
    exec("SET SESSION time_zone = '+00:00'");
  } catch(...) {
    mysql_close(conn_);
    throw;
  }
}

MysqlDriver::~MysqlDriver() {
  cache_.clear(); // statement は接続より先に閉じる
  mysql_close(conn_);
}

void MysqlDriver::set_statement_timeout(std::chrono::milliseconds timeout) {
  const auto ms = timeout.count();
  exec(mariadb_ ? std::format("SET SESSION max_statement_time = {}.{:03}", ms / 1000, ms % 1000) : std::format("SET SESSION max_execution_time = {}", ms));
}

Rows MysqlDriver::exec(std::string_view sql, std::span<const Value> params) {
  std::vector<std::vector<Value>> rows;
  Rows out = exec_each(sql, params, [&](std::vector<Value>& row) { rows.push_back(std::move(row)); });
  out.rows = std::move(rows);
  return out;
}

Rows MysqlDriver::exec_each(std::string_view sql, std::span<const Value> params, const RowSink& sink) {
  if(sql == "BEGIN" || sql == "ROLLBACK") rolled_back_ = false;
  // 引数のない SELECT 以外は text protocol (SAVEPOINT などは prepared statement にできない)。
  // SELECT は binary protocol の方が、サーバーの変換と転送が少ない。
  return params.empty() && !sql.starts_with("SELECT ") ? plain(sql, sink) : prepared(sql, params, sink);
}

[[noreturn]] void MysqlDriver::fail(const char* msg, unsigned code) {
  // client 側エラーと、サーバーが接続を切ったエラーは接続を捨てる。
  if((code >= 2000 && code < 3000) || code == 1053 || code == 1927 || code == 4031) broken_ = true;
  const std::string text = "mysql: " + redact(msg, code);
  // deadlock などは transaction 全体が rollback され、以降の文は autocommit になる。
  if(code == 1020 || code == 1213) rolled_back_ = true;
  // errno は MySQL と MariaDB で番号が重ならないものだけを使う。
  switch(code) {
    case 1062:
    case 1586: throw UniqueViolation(text);
    case 1216:
    case 1217:
    case 1451:
    case 1452: throw ForeignKeyViolation(text);
    case 1020: // MariaDB の snapshot isolation の競合
    case 1205:
    case 1213: throw SerializationFailure(text);
    case 1053:
    case 1927:
    case 2002:
    case 2003:
    case 2006:
    case 2013:
    case 2055:
    case 4031: throw ConnectionError(text);
    default: throw Error(text);
  }
}

Value MysqlDriver::decode(const MYSQL_FIELD& f, std::string s) {
  switch(f.type) {
    case MYSQL_TYPE_TINY:
    case MYSQL_TYPE_SHORT:
    case MYSQL_TYPE_INT24:
    case MYSQL_TYPE_LONG:
    case MYSQL_TYPE_LONGLONG:
    case MYSQL_TYPE_YEAR: return std::int64_t{std::atoll(s.c_str())};
    case MYSQL_TYPE_FLOAT:
    case MYSQL_TYPE_DOUBLE: return std::strtod(s.c_str(), nullptr);
    case MYSQL_TYPE_TINY_BLOB:
    case MYSQL_TYPE_MEDIUM_BLOB:
    case MYSQL_TYPE_LONG_BLOB:
    case MYSQL_TYPE_BLOB:
    case MYSQL_TYPE_STRING:
    case MYSQL_TYPE_VAR_STRING:
      if(f.charsetnr == 63) { // binary
        auto* p = reinterpret_cast<const std::byte*>(s.data());
        return Blob(p, p + s.size());
      }
      return s;
    default: return s;
  }
}

Rows MysqlDriver::plain(std::string_view sql, const RowSink& sink) {
  if(mysql_real_query(conn_, sql.data(), sql.size())) fail(mysql_error(conn_), mysql_errno(conn_));
  Rows out;
  const Result res(mysql_store_result(conn_), &mysql_free_result);
  if(!res) {
    if(mysql_field_count(conn_)) fail(mysql_error(conn_), mysql_errno(conn_));
    out.affected = static_cast<std::int64_t>(mysql_affected_rows(conn_));
    out.last_id = static_cast<std::int64_t>(mysql_insert_id(conn_));
    return out;
  }
  const unsigned n = mysql_num_fields(res.get());
  const MYSQL_FIELD* fields = mysql_fetch_fields(res.get());
  for(unsigned i = 0; i < n; ++i) out.columns.emplace_back(fields[i].name);
  std::vector<Value> row;
  while(MYSQL_ROW r = mysql_fetch_row(res.get())) {
    const unsigned long* len = mysql_fetch_lengths(res.get());
    row.clear();
    row.reserve(n);
    for(unsigned i = 0; i < n; ++i) row.push_back(r[i] ? decode(fields[i], std::string(r[i], len[i])) : Value{});
    sink(row);
  }
  return out;
}

Rows MysqlDriver::prepared(std::string_view sql, std::span<const Value> params, const RowSink& sink) {
  const bool cached = cache_.accepts(sql);
  // 次の実行に結果を残さずに戻す。失敗した statement は再利用せずに閉じる。
  struct Lease {
    detail::StmtCache<Stmt>& cache;
    std::string_view sql;
    MYSQL* conn;
    bool cached;
    Stmt stmt{nullptr, &mysql_stmt_close};
    bool ok = false;
    ~Lease() {
      // CALL の後続の結果は statement を閉じないと読み捨てられないので、再利用しない。
      if(!cached || !ok || mysql_more_results(conn)) return;
      mysql_stmt_free_result(stmt.get());
      cache.give_back(sql, std::move(stmt));
    }
  } lease{cache_, sql, conn_, cached};
  if(cached)
    if(auto found = cache_.take(sql)) lease.stmt = std::move(*found);
  if(!lease.stmt) {
    lease.stmt.reset(mysql_stmt_init(conn_));
    if(!lease.stmt) fail("out of memory", 0);
    if(mysql_stmt_prepare(lease.stmt.get(), sql.data(), sql.size())) fail(mysql_stmt_error(lease.stmt.get()), mysql_stmt_errno(lease.stmt.get()));
  }
  MYSQL_STMT* const st = lease.stmt.get();
  auto check = [&](int rc) {
    if(rc) fail(mysql_stmt_error(st), mysql_stmt_errno(st));
  };
  if(mysql_stmt_param_count(st) != params.size()) throw Error("mysql: parameter count mismatch");

  std::vector<MYSQL_BIND> in(params.size()); // 値初期化でゼロ埋め
  std::vector<std::string> decimals(params.size());
  for(std::size_t i = 0; i < params.size(); ++i) {
    const Value& v = params[i];
    MYSQL_BIND& b = in[i];
    if(auto* n = std::get_if<std::int64_t>(&v)) {
      b.buffer_type = MYSQL_TYPE_LONGLONG;
      b.buffer = const_cast<std::int64_t*>(n);
    } else if(auto* d = std::get_if<double>(&v)) {
      b.buffer_type = MYSQL_TYPE_DOUBLE;
      b.buffer = const_cast<double*>(d);
    } else if(auto* s = std::get_if<std::string>(&v)) {
      b.buffer_type = MYSQL_TYPE_STRING;
      b.buffer = const_cast<char*>(s->data());
      b.buffer_length = s->size();
    } else if(auto* x = std::get_if<Scaled>(&v)) {
      // 文字列として渡すと DECIMAL との比較が浮動小数になるので、DECIMAL と指定する。
      decimals[i] = to_string(*x);
      b.buffer_type = MYSQL_TYPE_NEWDECIMAL;
      b.buffer = decimals[i].data();
      b.buffer_length = decimals[i].size();
    } else if(auto* bl = std::get_if<Blob>(&v)) {
      b.buffer_type = MYSQL_TYPE_BLOB;
      // 空 Blob の data() は nullptr になりうる。そのまま渡すと NULL として扱われる。
      static std::byte empty{};
      b.buffer = bl->empty() ? &empty : const_cast<std::byte*>(bl->data());
      b.buffer_length = bl->size();
    } else {
      b.buffer_type = MYSQL_TYPE_NULL;
    }
  }
  check(mysql_stmt_bind_param(st, in.data()));
  if(mysql_stmt_execute(st)) {
    // Connector は列の数が変わった statement を使い続けられないので、prepare し直す。
    // 文はサーバーで実行済みなので、やり直すのは SELECT だけにする (二重の書き込みを避ける)。
    if(!cached || mysql_stmt_errno(st) != CR_NEW_STMT_METADATA) check(1);
    lease.stmt.reset();
    if(sql.starts_with("SELECT ")) return prepared(sql, params, sink);
    throw Error("mysql: the result columns changed; the statement ran but its result was discarded");
  }

  Rows out;
  const Result meta(mysql_stmt_result_metadata(st), &mysql_free_result);
  if(!meta) {
    out.affected = static_cast<std::int64_t>(mysql_stmt_affected_rows(st));
    out.last_id = static_cast<std::int64_t>(mysql_stmt_insert_id(st));
    lease.ok = true;
    return out;
  }
  const unsigned n = mysql_num_fields(meta.get());
  const MYSQL_FIELD* fields = mysql_fetch_fields(meta.get());
  std::vector<MYSQL_BIND> res(n);
  std::vector<unsigned long> len(n);
  const std::unique_ptr<Flag[]> null(new Flag[n]());
  std::vector<double> reals(n);
  std::vector<std::int64_t> ints(n);
  std::vector<float> floats(n);
  // 短い値は fetch で直接受け取り、収まらない列だけ読み直す。
  constexpr std::size_t inline_size = 128;
  std::vector<char> buffers(n * inline_size);
  enum class Kind { integer, real, single, bytes };
  std::vector<Kind> kinds(n, Kind::bytes);
  for(unsigned i = 0; i < n; ++i) {
    out.columns.emplace_back(fields[i].name);
    res[i].length = &len[i];
    res[i].is_null = &null[i];
    switch(fields[i].type) {
      // MariaDB Connector/C は浮動小数の文字列としての長さを返さないので、直接受け取る。
      case MYSQL_TYPE_FLOAT: kinds[i] = Kind::single; break;
      case MYSQL_TYPE_DOUBLE: kinds[i] = Kind::real; break;
      case MYSQL_TYPE_TINY:
      case MYSQL_TYPE_SHORT:
      case MYSQL_TYPE_INT24:
      case MYSQL_TYPE_LONG:
      case MYSQL_TYPE_YEAR: kinds[i] = Kind::integer; break;
      case MYSQL_TYPE_LONGLONG:
        if(!(fields[i].flags & UNSIGNED_FLAG)) kinds[i] = Kind::integer;
        break;
      default: break;
    }
    if(kinds[i] == Kind::single) {
      res[i].buffer_type = MYSQL_TYPE_FLOAT;
      res[i].buffer = &floats[i];
    } else if(kinds[i] == Kind::real) {
      res[i].buffer_type = MYSQL_TYPE_DOUBLE;
      res[i].buffer = &reals[i];
    } else if(kinds[i] == Kind::integer) {
      res[i].buffer_type = MYSQL_TYPE_LONGLONG;
      res[i].buffer = &ints[i];
    } else {
      res[i].buffer_type = MYSQL_TYPE_STRING;
      res[i].buffer = &buffers[i * inline_size];
      res[i].buffer_length = inline_size;
    }
  }
  check(mysql_stmt_bind_result(st, res.data()));
  check(mysql_stmt_store_result(st));
  int rc;
  std::vector<Value> row;
  while((rc = mysql_stmt_fetch(st)) == 0 || rc == MYSQL_DATA_TRUNCATED) {
    row.clear();
    row.reserve(n);
    for(unsigned i = 0; i < n; ++i) {
      if(null[i]) {
        row.emplace_back();
        continue;
      }
      if(kinds[i] == Kind::real) {
        row.emplace_back(reals[i]);
        continue;
      }
      if(kinds[i] == Kind::single) { // text protocol と同じく、float の最短の表記を double にする
        row.emplace_back(std::strtod(std::format("{}", floats[i]).c_str(), nullptr));
        continue;
      }
      if(kinds[i] == Kind::integer) {
        row.emplace_back(ints[i]);
        continue;
      }
      std::string s;
      if(len[i] <= inline_size) {
        s.assign(&buffers[i * inline_size], len[i]);
      } else {
        s.resize(len[i]);
        MYSQL_BIND one{};
        one.buffer_type = MYSQL_TYPE_STRING;
        one.buffer = s.data();
        one.buffer_length = len[i];
        check(mysql_stmt_fetch_column(st, &one, i, 0));
      }
      row.push_back(decode(fields[i], std::move(s)));
    }
    sink(row);
  }
  if(rc != MYSQL_NO_DATA) check(rc);
  lease.ok = true;
  return out;
}

std::unique_ptr<Driver> mysql(const MysqlConfig& config) {
  return std::make_unique<MysqlDriver>(config);
}

} // namespace orm
