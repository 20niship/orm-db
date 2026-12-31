#include "drv/postgres/driver.hpp"

#include <cstdlib>
#include <format>

#include "drv/postgres/placeholders.hpp"

namespace orm {

PostgresDriver::PostgresDriver(const std::string& conninfo) : conn_(PQconnectdb(conninfo.c_str())) {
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
  } catch(...) {
    PQfinish(conn_);
    throw;
  }
}

PostgresDriver::~PostgresDriver() {
  PQfinish(conn_);
}

Rows PostgresDriver::exec(std::string_view sql, std::span<const Value> params) {
  const std::string text = params.empty() ? std::string(sql) : to_dollar_placeholders(sql);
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
    lengths[i] = static_cast<int>(storage[i].size());
  }
  // PQexecParams は 1 文しか受け付けない (stacked query 不可)。
  const std::unique_ptr<PGresult, decltype(&PQclear)> res(PQexecParams(conn_, text.c_str(), static_cast<int>(params.size()), nullptr, values.data(), lengths.data(), formats.data(), 0), &PQclear);
  const auto status = PQresultStatus(res.get());
  if(status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK) {
    // DETAIL は行の値を含むので、主メッセージだけを返す。
    const char* msg = PQresultErrorField(res.get(), PG_DIAG_MESSAGE_PRIMARY);
    const std::string text = std::string("postgres: ") + (msg ? msg : PQerrorMessage(conn_));
    const char* field = PQresultErrorField(res.get(), PG_DIAG_SQLSTATE);
    const std::string_view state = field ? field : "";
    if(state == "23505") throw UniqueViolation(text);
    if(state == "23503" || state == "23001") throw ForeignKeyViolation(text); // 23001 は RESTRICT (PostgreSQL 18)
    if(state == "40001" || state == "40P01" || state == "55P03") throw SerializationFailure(text);
    if(state.starts_with("08") || state.starts_with("57P") || PQstatus(conn_) != CONNECTION_OK) throw ConnectionError(text);
    throw Error(text);
  }
  // 失敗した transaction の COMMIT は、エラーにならず ROLLBACK される。
  if(sql == "COMMIT" && std::string_view(PQcmdStatus(res.get())) == "ROLLBACK") throw Error("postgres: transaction was rolled back because a statement in it failed");
  Rows out;
  const int n = PQnfields(res.get());
  for(int c = 0; c < n; ++c) out.columns.emplace_back(PQfname(res.get(), c));
  for(int r = 0; r < PQntuples(res.get()); ++r) {
    auto& row = out.rows.emplace_back();
    for(int c = 0; c < n; ++c) row.push_back(decode(res.get(), r, c));
  }
  out.affected = std::atoll(PQcmdTuples(res.get()));
  return out;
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
