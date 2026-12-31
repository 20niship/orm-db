#include "orm/db.hpp"

namespace orm {

void Frag::render(Dialect d, std::string& sql, std::vector<Value>& params) const {
  for(auto& p : parts) {
    if(auto* s = std::get_if<std::string>(&p))
      sql += *s;
    else if(auto* i = std::get_if<Ident>(&p))
      sql += quote_ident(d, i->name);
    else
      sql += '?', params.push_back(std::get<Value>(p));
  }
}

Rows Db::run(std::string_view sql, std::span<const Value> params) {
  if(!on_query) return driver_->exec(sql, params);
  const auto start = std::chrono::steady_clock::now();
  // hook の例外を外へ出すと、実行済みの文や COMMIT が失敗に見えてしまう。
  const auto report = [&](std::int64_t rows, bool failed) noexcept {
    try {
      on_query({sql, std::chrono::steady_clock::now() - start, rows, failed});
    } catch(...) {
    }
  };
  Rows out;
  try {
    out = driver_->exec(sql, params);
  } catch(...) {
    report(0, true);
    throw;
  }
  report(out.columns.empty() ? out.affected : static_cast<std::int64_t>(out.rows.size()), false);
  return out;
}

Rows Db::run(const Frag& f) {
  std::string sql;
  std::vector<Value> params;
  f.render(dialect(), sql, params);
  return run(sql, params);
}

Frag Db::insert_frag(const char* table, const std::vector<const char*>& cols, const std::vector<Value>& values) const {
  Frag f;
  f.add("INSERT INTO ").id(table);
  if(cols.empty()) {
    f.add(dialect() == Dialect::mysql ? " () VALUES ()" : " DEFAULT VALUES");
    return f;
  }
  for(std::size_t i = 0; i < cols.size(); ++i) f.add(i ? ", " : " (").id(cols[i]);
  f.add(") VALUES ");
  for(std::size_t i = 0; i < values.size(); ++i) {
    f.add(i % cols.size() ? ", " : i ? "), (" : "(").val(values[i]);
  }
  f.add(")");
  return f;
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

} // namespace orm
