#include "drv/postgres/driver.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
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

// 'now' などの literal は prepare した時点の値に固定されるので、再利用しない。
bool has_time_literal(std::string_view sql) {
  if(!sql.contains('\'')) return false;
  std::string lower(sql);
  for(char& c : lower)
    if(c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return std::ranges::any_of(std::array{"now'", "today'", "tomorrow'", "yesterday'"}, [&](const char* word) { return lower.contains(word); });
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
  std::vector<std::string> storage(params.size()); // 数値を文字列にしたもの。文字列と Blob はコピーしない
  std::vector<const char*> values(params.size(), nullptr);
  std::vector<int> lengths(params.size(), 0), formats(params.size(), 0);
  for(std::size_t i = 0; i < params.size(); ++i) {
    const Value& v = params[i];
    if(std::holds_alternative<std::monostate>(v)) continue;
    if(auto* s = std::get_if<std::string>(&v)) {
      if(s->find('\0') != std::string::npos) throw Error("postgres: text cannot contain NUL");
      values[i] = s->c_str();
      lengths[i] = detail::int_length(s->size());
      continue;
    }
    if(auto* b = std::get_if<Blob>(&v)) {
      // 空の Blob の data() は nullptr になりうる。そのまま渡すと NULL になる。
      values[i] = b->empty() ? "" : reinterpret_cast<const char*>(b->data());
      lengths[i] = detail::int_length(b->size());
      formats[i] = 1;
      continue;
    }
    if(auto* n = std::get_if<std::int64_t>(&v))
      storage[i] = std::to_string(*n);
    else if(auto* x = std::get_if<Scaled>(&v))
      storage[i] = to_string(*x);
    else
      storage[i] = std::format("{}", std::get<double>(v));
    values[i] = storage[i].c_str();
    lengths[i] = detail::int_length(storage[i].size());
  }
  flush_discarded();
  // PQexecParams と PQprepare は 1 文しか受け付けない (stacked query 不可)。
  using Result = std::unique_ptr<PGresult, decltype(&PQclear)>;
  const int n_params = detail::int_length(params.size());
  // 引数のない SELECT も再利用して、全件の読み出しを binary で受け取る。transaction の中では、
  // 列の型が変わった文をやり直せないので再利用しない。
  const bool select = text.starts_with("SELECT ");
  const bool cached = (!params.empty() || (select && PQtransactionStatus(conn_) == PQTRANS_IDLE)) && cache_.accepts(text) && !has_time_literal(text);
  const auto run = [&]() -> Result {
    if(!cached) return {PQexecParams(conn_, text.c_str(), n_params, nullptr, values.data(), lengths.data(), formats.data(), 0), &PQclear};
    Prepared* st = cache_.find(text);
    if(!st) {
      std::string name = "orm_s" + std::to_string(++next_name_);
      Result prepared(PQprepare(conn_, name.c_str(), text.c_str(), n_params, nullptr), &PQclear);
      if(PQresultStatus(prepared.get()) != PGRES_COMMAND_OK) return prepared;
      Stmt owned(new std::string(std::move(name)), Deallocate{this});
      const bool binary = select && binary_result(*owned);
      st = cache_.put(text, Prepared{std::move(owned), binary});
    }
    return {PQexecPrepared(conn_, st->name->c_str(), n_params, values.data(), lengths.data(), formats.data(), st->binary), &PQclear};
  };
  Result res = run();
  if(cached && PQresultStatus(res.get()) != PGRES_COMMAND_OK && PQresultStatus(res.get()) != PGRES_TUPLES_OK) {
    // 引数の型は prepare で固定されるので、失敗した文は捨てて次の実行で作り直す。
    // すぐにやり直すのは、この文が実行前に拒否された場合だけ。関数や procedure の中のエラーで二重に実行しない。
    const auto field = [&](int code) {
      const char* v = PQresultErrorField(res.get(), code);
      return std::string_view(v ? v : "");
    };
    const Prepared* st = cache_.find(text);
    const std::string_view state = field(PG_DIAG_SQLSTATE), source = field(PG_DIAG_SOURCE_FUNCTION);
    const bool changed = state == "0A000" && source == "RevalidateCachedQuery";
    // 引用符は message の言語で違うので、名前だけを確かめる。
    const bool missing = st && state == "26000" && source == "FetchPreparedStatement" && field(PG_DIAG_MESSAGE_PRIMARY).contains(*st->name);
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
  // 型と形式は列ごとに 1 回だけ取る (値ごとに取ると、大量の読み出しで目立つ)。
  std::vector<std::pair<Oid, bool>> formats_of;
  for(int c = 0; c < n; ++c) {
    out.columns.emplace_back(PQfname(res.get(), c));
    formats_of.emplace_back(PQftype(res.get(), c), PQfformat(res.get(), c) == 1);
  }
  std::vector<Value> row;
  for(int r = 0; r < PQntuples(res.get()); ++r) {
    row.clear();
    row.reserve(static_cast<std::size_t>(n));
    for(int c = 0; c < n; ++c) row.push_back(decode(res.get(), r, c, formats_of[c].first, formats_of[c].second));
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

namespace {
// network byte order (big endian) の値を読む。
template <class T> T from_network(const char* s) {
  T v;
  std::memcpy(&v, s, sizeof v);
  if constexpr(std::endian::native == std::endian::little) v = std::byteswap(v);
  return v;
}
} // namespace

// decode_binary() が扱える型だけの結果なら true。
bool PostgresDriver::binary_result(const std::string& name) const {
  const std::unique_ptr<PGresult, decltype(&PQclear)> res(PQdescribePrepared(conn_, name.c_str()), &PQclear);
  if(PQresultStatus(res.get()) != PGRES_COMMAND_OK) return false;
  for(int c = 0; c < PQnfields(res.get()); ++c) {
    switch(PQftype(res.get(), c)) {
      case 16:   // bool
      case 17:   // bytea
      case 19:   // name
      case 20:   // int8
      case 21:   // int2
      case 23:   // int4
      case 25:   // text
      case 114:  // json
      case 701:  // float8 (float4 は text と値が変わるので含めない)
      case 1042: // bpchar
      case 1043: // varchar
      case 3802: // jsonb
        break;
      default: return false;
    }
  }
  return true;
}

// 固定長の型 (16, 20, 21, 23, 701) では length を使わない (decode() は 0 を渡す)。
Value PostgresDriver::decode_binary(const char* s, int length, Oid type) {
  switch(type) {
    case 16: return std::int64_t{s[0] != 0};
    case 20: return static_cast<std::int64_t>(from_network<std::uint64_t>(s));
    case 21: return std::int64_t{static_cast<std::int16_t>(from_network<std::uint16_t>(s))};
    case 23: return std::int64_t{static_cast<std::int32_t>(from_network<std::uint32_t>(s))};
    case 701: return std::bit_cast<double>(from_network<std::uint64_t>(s));
    case 17: {
      auto* p = reinterpret_cast<const std::byte*>(s);
      return Blob(p, p + length);
    }
    case 3802:
      if(length < 1 || s[0] != 1) throw Error("postgres: unknown jsonb version");
      return std::string(s + 1, static_cast<std::size_t>(length - 1));
    default: return std::string(s, static_cast<std::size_t>(length));
  }
}

Value PostgresDriver::decode(const PGresult* res, int r, int c, Oid type, bool binary) {
  if(PQgetisnull(res, r, c)) return std::monostate{};
  const char* s = PQgetvalue(res, r, c);
  if(binary) {
    // 固定長の型は長さを使わないので、聞かない。
    const bool fixed = type == 16 || type == 20 || type == 21 || type == 23 || type == 701;
    return decode_binary(s, fixed ? 0 : PQgetlength(res, r, c), type);
  }
  switch(type) {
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
