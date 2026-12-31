#include "drv/postgres/introspect.hpp"

#include <algorithm>
#include <cstdio>
#include <map>

namespace orm::introspect {
namespace {

using detail::number;
using detail::text;

// format_type() の表記を列の型にする。
void set_type(Column& c, const std::string& type) {
  static const std::map<std::string, Type> simple{
    {"boolean", Type::boolean},
    {"integer", Type::int32},
    {"bigint", Type::int64},
    {"double precision", Type::real},
    {"bytea", Type::blob},
    {"timestamp with time zone", Type::timestamptz},
    {"timestamp without time zone", Type::timestamp},
    {"date", Type::date},
    {"time without time zone", Type::time},
    {"text", Type::text},
    {"uuid", Type::uuid},
    {"jsonb", Type::json},
  };
  if(const auto it = simple.find(type); it != simple.end()) {
    c.type = it->second;
    return;
  }
  int a = 0, b = 0, end = 0;
  const int size = static_cast<int>(type.size());
  if(std::sscanf(type.c_str(), "character varying(%d)%n", &a, &end) == 1 && end == size) {
    c.type = Type::text;
    c.max_len = a;
  } else if(std::sscanf(type.c_str(), "numeric(%d,%d)%n", &a, &b, &end) == 2 && end == size && a >= 1 && a <= 18 && b >= 0 && b <= a) {
    c.type = Type::decimal;
    c.precision = a;
    c.scale = b;
  } else {
    c.type = Type::text;
    c.db_type = type;
  }
}

constexpr std::string_view tables_of_schema = " JOIN pg_namespace n ON n.oid = t.relnamespace WHERE n.nspname = current_schema() AND t.relkind IN ('r', 'p') AND NOT t.relispartition";

Rows catalog(Db& db, const std::string& select, const std::string& condition, const std::string& order) {
  return db.run(select + std::string(tables_of_schema) + condition + order);
}

} // namespace

Report read_postgres(Db& db) {
  Report r;
  for(auto& row : db.run("SELECT t.relname, t.relkind FROM pg_class t JOIN pg_namespace n ON n.oid = t.relnamespace "
                         "WHERE n.nspname = current_schema() AND t.relkind IN ('r', 'p', 'v', 'm', 'f') AND NOT t.relispartition ORDER BY t.relname")
                    .rows) {
    const std::string name = text(row[0]), kind = text(row[1]);
    if(name == "_orm_migrations")
      r.has_history = true;
    else if(kind == "r" || kind == "p")
      r.schema.push_back({name, {}, {}});
    else
      detail::warn(r, "view or foreign table is skipped", name);
  }

  for(auto& row : catalog(db,
                          "SELECT t.relname, a.attname, format_type(a.atttypid, a.atttypmod), a.attnotnull, pg_get_expr(d.adbin, d.adrelid), a.attidentity, a.attgenerated "
                          "FROM pg_class t JOIN pg_attribute a ON a.attrelid = t.oid AND a.attnum > 0 AND NOT a.attisdropped "
                          "LEFT JOIN pg_attrdef d ON d.adrelid = t.oid AND d.adnum = a.attnum",
                          "", " ORDER BY t.relname, a.attnum")
                    .rows) {
    Table* t = detail::find(r, text(row[0]));
    if(!t) continue;
    Column c;
    c.name = text(row[1]);
    if(!text(row[6]).empty()) {
      detail::warn(r, "generated column is skipped", t->name, c.name);
      continue;
    }
    set_type(c, text(row[2]));
    c.nullable = number(row[3]) == 0;
    c.def = text(row[4]);
    const std::string identity = text(row[5]);
    c.auto_inc = !identity.empty();
    if(identity == "a") detail::warn(r, "GENERATED ALWAYS rejects explicit values", t->name, c.name);
    if(c.def.starts_with("nextval(")) {
      detail::warn(r, "serial is read as auto_increment (not an identity column)", t->name, c.name);
      c.auto_inc = true;
      c.def.clear();
    }
    t->columns.push_back(std::move(c));
  }

  const Rows indexes = catalog(db,
                               "SELECT t.relname, i.relname, x.indisunique, x.indisprimary, x.indpred IS NULL AND x.indexprs IS NULL AND m.amname = 'btree', a.attname "
                               "FROM pg_index x JOIN pg_class t ON t.oid = x.indrelid JOIN pg_class i ON i.oid = x.indexrelid JOIN pg_am m ON m.oid = i.relam "
                               "CROSS JOIN LATERAL unnest(x.indkey::int2[]) WITH ORDINALITY k(attnum, pos) "
                               "LEFT JOIN pg_attribute a ON a.attrelid = t.oid AND a.attnum = k.attnum",
                               " AND k.pos <= x.indnkeyatts", " ORDER BY t.relname, i.relname, k.pos");
  for(std::size_t i = 0; i < indexes.rows.size();) {
    const auto& row = indexes.rows[i];
    const std::string table = text(row[0]), name = text(row[1]);
    std::vector<std::string> columns;
    for(; i < indexes.rows.size() && text(indexes.rows[i][0]) == table && text(indexes.rows[i][1]) == name; ++i) columns.push_back(text(indexes.rows[i][5]));
    Table* t = detail::find(r, table);
    if(!t) continue;
    if(number(row[3]) != 0) {
      for(auto& column : columns)
        if(Column* c = detail::find(*t, column)) c->pk = true;
    } else if(number(row[4]) == 0) {
      detail::warn(r, "partial, expression or non-btree index is skipped", table, name);
    } else {
      detail::add_index(r, *t, columns, number(row[2]) != 0, name);
    }
  }

  for(auto& row : catalog(db,
                          "SELECT t.relname, o.conname, a.attname, ft.relname, fa.attname, o.confdeltype, o.confupdtype, array_length(o.conkey, 1), "
                          "fn.nspname = current_schema() "
                          "FROM pg_constraint o JOIN pg_class t ON t.oid = o.conrelid JOIN pg_class ft ON ft.oid = o.confrelid JOIN pg_namespace fn ON fn.oid = ft.relnamespace "
                          "JOIN pg_attribute a ON a.attrelid = t.oid AND a.attnum = o.conkey[1] JOIN pg_attribute fa ON fa.attrelid = ft.oid AND fa.attnum = o.confkey[1]",
                          " AND o.contype = 'f'", " ORDER BY t.relname, o.conname")
                    .rows) {
    Table* t = detail::find(r, text(row[0]));
    if(!t) continue;
    const std::string name = text(row[1]), column = text(row[2]), action = text(row[5]);
    Table* target = detail::find(r, text(row[3]));
    if(number(row[7]) != 1 || number(row[8]) == 0 || !target || !detail::find(*target, text(row[4]))) {
      detail::warn(r, "composite or cross-schema foreign key is skipped", t->name, name);
      continue;
    }
    if(text(row[6]) != "a") detail::warn(r, "ON UPDATE is not supported", t->name, name);
    if(action == "d") detail::warn(r, "ON DELETE SET DEFAULT is not supported", t->name, name);
    detail::add_foreign_key(r, *t, column, target->name, text(row[4]),
                            action == "c"   ? OnDelete::cascade
                            : action == "n" ? OnDelete::set_null
                            : action == "r" ? OnDelete::restrict_
                                            : OnDelete::no_action,
                            name);
  }

  for(auto& row : catalog(db,
                          "SELECT t.relname, o.conname, pg_get_expr(o.conbin, o.conrelid), a.attname "
                          "FROM pg_constraint o JOIN pg_class t ON t.oid = o.conrelid "
                          "LEFT JOIN pg_attribute a ON a.attrelid = t.oid AND a.attnum = o.conkey[1] AND array_length(o.conkey, 1) = 1",
                          " AND o.contype = 'c'", " ORDER BY t.relname, o.conname")
                    .rows) {
    Table* t = detail::find(r, text(row[0]));
    if(!t) continue;
    const std::string name = text(row[1]);
    Column* c = detail::find(*t, text(row[3]));
    const auto values = c ? detail::enum_values(detail::tokenize(text(row[2]), Dialect::postgres), c->name) : std::nullopt;
    if(!values || c->type != Type::text || c->max_len || !c->db_type.empty()) {
      detail::warn(r, "unsupported CHECK is skipped", t->name, name);
      continue;
    }
    c->type = Type::enumeration;
    c->values = *values;
    if(name != "ck_" + t->name + "_" + c->name) detail::warn(r, "CHECK name differs from the ORM naming, a migration that drops it will fail", t->name, name);
  }
  return r;
}

} // namespace orm::introspect
