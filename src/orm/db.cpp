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
  if(log) log(sql);
  return driver_->exec(sql, params);
}

Rows Db::run(const Frag& f) {
  std::string sql;
  std::vector<Value> params;
  f.render(dialect(), sql, params);
  return run(sql, params);
}

} // namespace orm
