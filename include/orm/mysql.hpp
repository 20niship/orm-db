// MySQL / MariaDB (libmysqlclient または MariaDB Connector/C)。
#pragma once
#include <mysql.h>

#include <cstdlib>
#include <type_traits>

#include "core.hpp"

namespace orm {

struct MysqlConfig {
  std::string host = "127.0.0.1", user, password, database;
  unsigned port = 3306;
  std::string unix_socket;
  std::string ssl_ca; // 指定すると TLS 必須 + サーバー証明書を検証
};

class MysqlDriver final : public Driver {
public:
  explicit MysqlDriver(const MysqlConfig& c) : conn_(mysql_init(nullptr)) {
    if(!conn_) throw Error("mysql: out of memory");
    const unsigned timeout = 10;
    mysql_options(conn_, MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
    mysql_options(conn_, MYSQL_SET_CHARSET_NAME, "utf8mb4");
    if(!c.ssl_ca.empty()) {
      mysql_ssl_set(conn_, nullptr, nullptr, c.ssl_ca.c_str(), nullptr, nullptr);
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
      throw Error("mysql connect: " + msg);
    }
    // 識別子の quote と文字列の解釈をサーバー設定に依存させない。
    exec("SET SESSION sql_mode = 'STRICT_ALL_TABLES,NO_ENGINE_SUBSTITUTION'");
  }
  ~MysqlDriver() override { mysql_close(conn_); }
  MysqlDriver(const MysqlDriver&) = delete;
  MysqlDriver& operator=(const MysqlDriver&) = delete;

  Dialect dialect() const override { return Dialect::mysql; }
  bool ok() const override { return !broken_; }

  Rows exec(std::string_view sql, std::span<const Value> params = {}) override {
    // 引数なしは text protocol (SAVEPOINT などは prepared statement にできない)。
    return params.empty() ? plain(sql) : prepared(sql, params);
  }

private:
  using Flag = std::remove_pointer_t<decltype(MYSQL_BIND::is_null)>; // my_bool または bool
  using Result = std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)>;

  [[noreturn]] void fail(const char* msg, unsigned code) {
    if(code >= 2000 && code < 3000) broken_ = true; // client 側エラーは接続を捨てる
    throw Error(std::string("mysql: ") + msg);
  }

  static Value decode(const MYSQL_FIELD& f, std::string s) {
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

  Rows plain(std::string_view sql) {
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
    while(MYSQL_ROW r = mysql_fetch_row(res.get())) {
      const unsigned long* len = mysql_fetch_lengths(res.get());
      auto& row = out.rows.emplace_back();
      for(unsigned i = 0; i < n; ++i) row.push_back(r[i] ? decode(fields[i], std::string(r[i], len[i])) : Value{});
    }
    return out;
  }

  Rows prepared(std::string_view sql, std::span<const Value> params) {
    const std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)> st(mysql_stmt_init(conn_), &mysql_stmt_close);
    if(!st) fail("out of memory", 0);
    auto check = [&](int rc) {
      if(rc) fail(mysql_stmt_error(st.get()), mysql_stmt_errno(st.get()));
    };
    check(mysql_stmt_prepare(st.get(), sql.data(), sql.size()));
    if(mysql_stmt_param_count(st.get()) != params.size()) throw Error("mysql: parameter count mismatch");

    std::vector<MYSQL_BIND> in(params.size()); // 値初期化でゼロ埋め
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
    check(mysql_stmt_bind_param(st.get(), in.data()));
    check(mysql_stmt_execute(st.get()));

    Rows out;
    const Result meta(mysql_stmt_result_metadata(st.get()), &mysql_free_result);
    if(!meta) {
      out.affected = static_cast<std::int64_t>(mysql_stmt_affected_rows(st.get()));
      out.last_id = static_cast<std::int64_t>(mysql_stmt_insert_id(st.get()));
      return out;
    }
    const unsigned n = mysql_num_fields(meta.get());
    const MYSQL_FIELD* fields = mysql_fetch_fields(meta.get());
    std::vector<MYSQL_BIND> res(n);
    std::vector<unsigned long> len(n);
    const std::unique_ptr<Flag[]> null(new Flag[n]());
    for(unsigned i = 0; i < n; ++i) {
      out.columns.emplace_back(fields[i].name);
      res[i].buffer_type = MYSQL_TYPE_STRING; // まず長さだけ取り、列ごとに読み直す
      res[i].length = &len[i];
      res[i].is_null = &null[i];
    }
    check(mysql_stmt_bind_result(st.get(), res.data()));
    check(mysql_stmt_store_result(st.get()));
    int rc;
    while((rc = mysql_stmt_fetch(st.get())) == 0 || rc == MYSQL_DATA_TRUNCATED) {
      auto& row = out.rows.emplace_back();
      for(unsigned i = 0; i < n; ++i) {
        if(null[i]) {
          row.emplace_back();
          continue;
        }
        std::string s(len[i], '\0');
        if(len[i]) {
          MYSQL_BIND one{};
          one.buffer_type = MYSQL_TYPE_STRING;
          one.buffer = s.data();
          one.buffer_length = len[i];
          check(mysql_stmt_fetch_column(st.get(), &one, i, 0));
        }
        row.push_back(decode(fields[i], std::move(s)));
      }
    }
    if(rc != MYSQL_NO_DATA) check(rc);
    return out;
  }

  MYSQL* conn_;
  bool broken_ = false;
};

inline std::unique_ptr<Driver> mysql(const MysqlConfig& config) {
  return std::make_unique<MysqlDriver>(config);
}

} // namespace orm
