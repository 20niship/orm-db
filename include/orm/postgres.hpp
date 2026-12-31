#pragma once
#include <libpq-fe.h>

#include <cstdlib>
#include <format>

#include "core.hpp"
#include "placeholders.hpp"

namespace orm {

class PostgresDriver final : public Driver {
public:
  // conninfo は libpq の URI / key=value。本番では sslmode=verify-full を付ける。
  explicit PostgresDriver(const std::string& conninfo) : conn_(PQconnectdb(conninfo.c_str())) {
    if(PQstatus(conn_) != CONNECTION_OK) {
      const std::string msg = PQerrorMessage(conn_);
      PQfinish(conn_);
      throw Error("postgres connect: " + msg);
    }
    PQsetClientEncoding(conn_, "UTF8");
    PQsetNoticeProcessor(conn_, [](void*, const char*) {}, nullptr);
  }
  ~PostgresDriver() override { PQfinish(conn_); }
  PostgresDriver(const PostgresDriver&) = delete;
  PostgresDriver& operator=(const PostgresDriver&) = delete;

  Dialect dialect() const override { return Dialect::postgres; }
  bool ok() const override { return PQstatus(conn_) == CONNECTION_OK; }

  Rows exec(std::string_view sql, std::span<const Value> params = {}) override {
    const std::string text = params.empty() ? std::string(sql) : to_dollar_placeholders(sql);
    std::vector<std::string> storage(params.size());
    std::vector<const char*> values(params.size(), nullptr);
    std::vector<int> lengths(params.size(), 0), formats(params.size(), 0);
    for(std::size_t i = 0; i < params.size(); ++i) {
      const Value& v = params[i];
      if(std::holds_alternative<std::monostate>(v)) continue;
      if(auto* n = std::get_if<std::int64_t>(&v))
        storage[i] = std::to_string(*n);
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
      throw Error(std::string("postgres: ") + (msg ? msg : PQerrorMessage(conn_)));
    }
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

private:
  static Value decode(const PGresult* res, int r, int c) {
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
  PGconn* conn_;
};

inline std::unique_ptr<Driver> postgres(const std::string& conninfo) {
  return std::make_unique<PostgresDriver>(conninfo);
}

} // namespace orm
