#include "drv/postgres/driver.hpp"

#include <cstdlib>
#include <format>

#include "drv/postgres/placeholders.hpp"

namespace orm {

namespace {
// libpq の解析エラーは接続文字列の一部 (パスワードを含みうる) を返すので、先に解析して定型文にする。
PGconn* open(const std::string& conninfo) {
  if(conninfo.find('=') != std::string::npos || conninfo.find("://") != std::string::npos) {
    const std::unique_ptr<PQconninfoOption, decltype(&PQconninfoFree)> parsed(PQconninfoParse(conninfo.c_str(), nullptr), &PQconninfoFree);
    if(!parsed) throw ConnectionError("postgres connect: invalid connection string");
  }
  return PQconnectdb(conninfo.c_str());
}
} // namespace

PostgresDriver::PostgresDriver(const std::string& conninfo) : conn_(open(conninfo)) {
  if(PQstatus(conn_) != CONNECTION_OK) {
    const std::string msg = PQerrorMessage(conn_);
    PQfinish(conn_);
    throw ConnectionError("postgres connect: " + msg);
  }
  PQsetClientEncoding(conn_, "UTF8");
  PQsetNoticeProcessor(conn_, [](void*, const char*) {}, nullptr);
  // 時刻の解釈と表記をサーバー設定に依存させない。
  try {
    exec("SET TIME ZONE 'UTC'");
    exec("SET DateStyle TO ISO, YMD");
    // DDL の文字列リテラルで backslash を文字として扱う (off だと引用符の外に出られる)。
    exec("SET standard_conforming_strings = on");
  } catch(...) {
    PQfinish(conn_);
    throw;
  }
}

void PostgresDriver::Deallocate::operator()(std::string* name) const {
  const std::unique_ptr<std::string> owned(name);
  if(!self->forgetting_) self->discarded_.push_back(std::move(*owned));
}

PostgresDriver::~PostgresDriver() {
  forgetting_ = true; // 接続を閉じれば解放される
  cache_.clear();
  PQfinish(conn_);
}

Rows PostgresDriver::exec(std::string_view sql, std::span<const Value> params) {
  std::vector<std::vector<Value>> rows;
  Rows out = exec_each(sql, params, [&](std::vector<Value>& row) { rows.push_back(std::move(row)); });
  out.rows = std::move(rows);
  return out;
}

Rows PostgresDriver::exec_each(std::string_view sql, std::span<const Value> params, const RowSink& sink) {
  // libpq は C 文字列として読むので、黙って切り詰めないように拒否する。
  if(sql.find('\0') != std::string_view::npos) throw Error("postgres: SQL cannot contain NUL");
  // bind 値がなくても `??` を `?` にする。
  const std::string text = to_dollar_placeholders(sql);
  std::vector<std::string> storage(params.size());
  std::vector<const char*> values(params.size(), nullptr);
  std::vector<int> lengths(params.size(), 0), formats(params.size(), 0);
  for(std::size_t i = 0; i < params.size(); ++i) {
    const Value& v = params[i];
    if(std::holds_alternative<std::monostate>(v)) continue;
    if(auto* n = std::get_if<std::int64_t>(&v))
      storage[i] = std::to_string(*n);
    else if(auto* x = std::get_if<Scaled>(&v))
      storage[i] = to_string(*x);
    else if(auto* d = std::get_if<double>(&v))
      storage[i] = std::format("{}", *d);
    else if(auto* s = std::get_if<std::string>(&v)) {
      if(s->find('\0') != std::string::npos) throw Error("postgres: text cannot contain NUL");
      storage[i] = *s;
    } else {
      const Blob& b = std::get<Blob>(v);
      storage[i].assign(reinterpret_cast<const char*>(b.data()), b.size());
      formats[i] = 1;
    }
    values[i] = storage[i].c_str();
    lengths[i] = detail::int_length(storage[i].size());
  }
  flush_discarded();
  // PQexecParams と PQprepare は 1 文しか受け付けない (stacked query 不可)。
  using Result = std::unique_ptr<PGresult, decltype(&PQclear)>;
  const int n_params = detail::int_length(params.size());
  const bool cached = !params.empty() && cache_.accepts(text);
  const auto run = [&]() -> Result {
    if(!cached) return {PQexecParams(conn_, text.c_str(), n_params, nullptr, values.data(), lengths.data(), formats.data(), 0), &PQclear};
    Stmt* st = cache_.find(text);
    if(!st) {
      std::string name = "orm_s" + std::to_string(++next_name_);
      Result prepared(PQprepare(conn_, name.c_str(), text.c_str(), n_params, nullptr), &PQclear);
      if(PQresultStatus(prepared.get()) != PGRES_COMMAND_OK) return prepared;
      st = cache_.put(text, Stmt(new std::string(std::move(name)), Deallocate{this}));
    }
    return {PQexecPrepared(conn_, (*st)->c_str(), n_params, values.data(), lengths.data(), formats.data(), 0), &PQclear};
  };
  Result res = run();
  if(cached && PQresultStatus(res.get()) != PGRES_COMMAND_OK && PQresultStatus(res.get()) != PGRES_TUPLES_OK) {
    // 引数の型は prepare で固定されるので、失敗した文は捨てて次の実行で作り直す。
    // すぐにやり直すのは、この文が実行前に拒否された場合だけ。関数や procedure の中のエラーで二重に実行しない。
    const auto field = [&](int code) {
      const char* v = PQresultErrorField(res.get(), code);
      return std::string_view(v ? v : "");
    };
    const Stmt* st = cache_.find(text);
    const std::string_view state = field(PG_DIAG_SQLSTATE), source = field(PG_DIAG_SOURCE_FUNCTION);
    const bool changed = state == "0A000" && source == "RevalidateCachedQuery";
    // 引用符は message の言語で違うので、名前だけを確かめる。
    const bool missing = st && state == "26000" && source == "FetchPreparedStatement" && field(PG_DIAG_MESSAGE_PRIMARY).contains(**st);
    forgetting_ = missing;
    cache_.erase(text);
    forgetting_ = false;
    if((changed || missing) && PQtransactionStatus(conn_) == PQTRANS_IDLE) {
      flush_discarded();
      res = run();
    }
  }
  const auto status = PQresultStatus(res.get());
  if(status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK) {
    // DETAIL は行の値を含むので、主メッセージだけを返す。
    const char* msg = PQresultErrorField(res.get(), PG_DIAG_MESSAGE_PRIMARY);
    const char* field = PQresultErrorField(res.get(), PG_DIAG_SQLSTATE);
    const std::string_view state = field ? field : "";
    // データの誤り (class 22) は主メッセージにも値が入るので、コードだけを返す。
    const std::string text = state.starts_with("22") ? "postgres: invalid data (SQLSTATE " + std::string(state) + ")" : std::string("postgres: ") + (msg ? msg : PQerrorMessage(conn_));
    if(state == "23505") throw UniqueViolation(text);
    if(state == "23503" || state == "23001") throw ForeignKeyViolation(text); // 23001 は RESTRICT (PostgreSQL 18)
    if(state == "40001" || state == "40P01" || state == "55P03") throw SerializationFailure(text);
    if(state.starts_with("08") || state.starts_with("57P") || PQstatus(conn_) != CONNECTION_OK) throw ConnectionError(text);
    throw Error(text);
  }
  // 失敗した transaction の COMMIT は、エラーにならず ROLLBACK される。
  if(sql == "COMMIT" && std::string_view(PQcmdStatus(res.get())) == "ROLLBACK") throw Error("postgres: transaction was rolled back because a statement in it failed");
  // 生SQL で解放された statement は忘れる。
  if(const std::string_view tag = PQcmdStatus(res.get()); tag == "DEALLOCATE ALL" || tag == "DISCARD ALL") {
    forgetting_ = true;
    cache_.clear();
    forgetting_ = false;
    discarded_.clear();
  }
  Rows out;
  const int n = PQnfields(res.get());
  for(int c = 0; c < n; ++c) out.columns.emplace_back(PQfname(res.get(), c));
  std::vector<Value> row;
  for(int r = 0; r < PQntuples(res.get()); ++r) {
    row.clear();
    row.reserve(static_cast<std::size_t>(n));
    for(int c = 0; c < n; ++c) row.push_back(decode(res.get(), r, c));
    sink(row);
  }
  out.affected = std::atoll(PQcmdTuples(res.get()));
  return out;
}

// 失敗した transaction の中では DEALLOCATE できず、失敗すると transaction を壊すので、外でだけ送る。
void PostgresDriver::flush_discarded() {
  if(discarded_.empty() || PQtransactionStatus(conn_) != PQTRANS_IDLE) return;
  for(const auto& name : discarded_) PQclear(PQexec(conn_, ("DEALLOCATE " + name).c_str()));
  discarded_.clear();
}

Value PostgresDriver::decode(const PGresult* res, int r, int c) {
  if(PQgetisnull(res, r, c)) return std::monostate{};
  const char* s = PQgetvalue(res, r, c);
  switch(PQftype(res, c)) {
    case 16: return std::int64_t{s[0] == 't'}; // bool
    case 20:
    case 21:
    case 23: return std::int64_t{std::atoll(s)}; // int8/2/4
    case 700:
    case 701: return std::strtod(s, nullptr); // float4/8
    case 17: {                                // bytea
      std::size_t len = 0;
      const std::unique_ptr<unsigned char, decltype(&PQfreemem)> raw(PQunescapeBytea(reinterpret_cast<const unsigned char*>(s), &len), &PQfreemem);
      if(!raw) throw Error("postgres: bytea decode failed");
      auto* p = reinterpret_cast<const std::byte*>(raw.get());
      return Blob(p, p + len);
    }
    default: return std::string(s, PQgetlength(res, r, c));
  }
}

std::unique_ptr<Driver> postgres(const std::string& conninfo) {
  return std::make_unique<PostgresDriver>(conninfo);
}

} // namespace orm
