// migration のテストの共通処理: 実 DB の catalog を比較できる形にする。
#pragma once
#include <algorithm>

#include "orm/migrate.hpp"
#include "test_util.hpp"

namespace test {

inline std::string text_of(const orm::Value& v) {
  if(auto* s = std::get_if<std::string>(&v)) return *s;
  if(auto* i = std::get_if<std::int64_t>(&v)) return std::to_string(*i);
  // MySQL の information_schema は文字列を binary で返すことがある。
  if(auto* b = std::get_if<orm::Blob>(&v)) return {reinterpret_cast<const char*>(b->data()), b->size()};
  return "NULL";
}

// 指定したテーブルの列、index、制約。列の順序は比べない。
inline std::vector<std::string> catalog(orm::Db& db, std::initializer_list<const char*> tables) {
  std::vector<std::string> out;
  for(const std::string table : tables) {
    const auto add = [&](const char* kind, const std::string& sql, const std::string& name) {
      const std::vector<orm::Value> params{name};
      for(auto& row : db.run(sql, params).rows) out.push_back(table + " " + kind + " " + text_of(row.at(0)));
    };
    switch(db.dialect()) {
      case orm::Dialect::sqlite:
        add("column", R"(SELECT name || ' ' || type || ' notnull=' || "notnull" || ' def=' || ifnull(dflt_value, '') || ' pk=' || pk FROM pragma_table_info(?))", table);
        add("index", R"(SELECT l.name || ' unique=' || l."unique" || ' ' || i.seqno || ' ' || i.name FROM pragma_index_list(?) l, pragma_index_info(l.name) i WHERE l.origin = 'c')", table);
        add("fk", R"(SELECT "from" || ' -> ' || "table" || '.' || "to" || ' ' || on_delete FROM pragma_foreign_key_list(?))", table);
        break;
      case orm::Dialect::postgres: {
        add("column",
            "SELECT concat_ws(' ', column_name, udt_name, character_maximum_length, numeric_precision, numeric_scale, is_nullable, column_default, is_identity) "
            "FROM information_schema.columns WHERE table_schema = current_schema() AND table_name = ?",
            table);
        add("index", "SELECT indexdef FROM pg_indexes WHERE schemaname = current_schema() AND tablename = ?", table);
        // PostgreSQL 18 の NOT NULL 制約 (contype = 'n') の名前は rename しても変わらないので除く。
        add("constraint", "SELECT conname || ' ' || pg_get_constraintdef(oid) FROM pg_constraint WHERE conrelid = to_regclass(?::text) AND contype <> 'n'", orm::quote_ident(db.dialect(), table));
        break;
      }
      case orm::Dialect::mysql:
        add("column", "SELECT CONCAT_WS(' ', column_name, column_type, is_nullable, column_default, extra) FROM information_schema.columns WHERE table_schema = DATABASE() AND table_name = ?", table);
        // MySQL が FK のために作る index は、FK を外しても残るので比べない。
        add("index",
            "SELECT CONCAT_WS(' ', index_name, non_unique, seq_in_index, column_name) FROM information_schema.statistics "
            "WHERE table_schema = DATABASE() AND table_name = ? AND index_name NOT LIKE 'fk!_%' ESCAPE '!'",
            table);
        add("fk",
            "SELECT CONCAT_WS(' ', k.constraint_name, k.column_name, k.referenced_table_name, k.referenced_column_name, r.delete_rule) "
            "FROM information_schema.key_column_usage k JOIN information_schema.referential_constraints r "
            "ON r.constraint_schema = k.constraint_schema AND r.constraint_name = k.constraint_name AND r.table_name = k.table_name "
            "WHERE k.table_schema = DATABASE() AND k.table_name = ?",
            table);
        add("check",
            "SELECT CONCAT_WS(' ', constraint_name, check_clause) FROM information_schema.check_constraints "
            "WHERE constraint_schema = DATABASE() AND constraint_name LIKE CONCAT('ck!_', ?, '!_%') ESCAPE '!'",
            table);
        break;
    }
  }
  std::ranges::sort(out);
  return out;
}

// テーブルがある DB と、その後始末。
struct Migrations {
  orm::Db& db;
  std::filesystem::path dir;
  std::initializer_list<const char*> tables;

  Migrations(orm::Db& db, const std::string& label, std::initializer_list<const char*> tables) : db(db), dir(temp(label + "_" + std::to_string(int(db.dialect())))), tables(tables) { drop(); }
  ~Migrations() {
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    try {
      drop();
    } catch(const orm::Error&) {
    }
  }
  // FK があってもテーブルを削除できるようにする。
  void drop() {
    const auto d = db.dialect();
    if(d == orm::Dialect::sqlite) db.run("PRAGMA foreign_keys = OFF");
    if(d == orm::Dialect::mysql) db.run("SET FOREIGN_KEY_CHECKS = 0");
    const auto one = [&](const char* t) { db.run("DROP TABLE IF EXISTS " + orm::quote_ident(d, t) + (d == orm::Dialect::postgres ? " CASCADE" : "")); };
    for(auto* t : tables) one(t);
    one("_orm_migrations");
    if(d == orm::Dialect::sqlite) db.run("PRAGMA foreign_keys = ON");
    if(d == orm::Dialect::mysql) db.run("SET FOREIGN_KEY_CHECKS = 1");
  }
  void step(const char* name, const orm::Schema& s) {
    REQUIRE(orm::migrate::generate(dir, name, s, db.dialect(), true).has_value());
    REQUIRE(orm::migrate::apply(db, dir).size() == 1);
    CHECK_FALSE(orm::migrate::generate(dir, "again", s, db.dialect()).has_value());
  }
};

inline std::int64_t scalar(orm::Db& db, const std::string& sql) {
  return std::stoll(text_of(db.run(sql).rows.at(0).at(0)));
}

} // namespace test
