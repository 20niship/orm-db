// 実 DB の catalog を読んだ結果と、DB ごとの読み取り (src/drv/*/introspect) の共通部分。
#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "orm/db.hpp"
#include "orm/schema.hpp"

namespace orm::introspect {

struct Report {
  Schema schema;                     // _orm_migrations は含まない
  std::vector<std::string> warnings; // 読み取れなかった項目など
  std::vector<std::string> lost;     // warnings のうち、SQLite のテーブル作り直しで失われるもの
  bool has_history = false;          // _orm_migrations があるか
};
// 現在の schema (PostgreSQL) / database (MySQL) のテーブルを読む。SELECT だけを実行する。
Report read(Db& db);

namespace detail {

// 端末に出す名前の制御文字を \xNN にする。
std::string printable(std::string_view s);
std::string text(const Value& v); // NULL は空文字列
std::int64_t number(const Value& v);

struct Token {
  enum Kind { word, name, string, punct }; // name は引用符で囲んだ識別子
  Kind kind;
  std::string text; // word は小文字。name と string は引用符を外した中身
};
std::vector<Token> tokenize(std::string_view sql, Dialect d);

// 列の CHECK が「列が文字列のどれか」なら、その値の一覧。
std::optional<std::vector<std::string>> enum_values(const std::vector<Token>& expr, std::string_view column);
// SqliteDdl の JSON の CHECK か、MariaDB が JSON 型に付ける CHECK。
bool is_json_check(const std::vector<Token>& expr, std::string_view column);

// DEFAULT のうち、安全に書き出せる定数だけを表す。
struct Default {
  enum Kind { none, number, string, keyword };
  Kind kind = none;
  std::string value;
  bool operator==(const Default&) const = default;
};
// 定数でなければ nullopt。制御文字を含む文字列も nullopt。
std::optional<Default> parse_default(Dialect d, std::string_view sql, bool numeric_column);
std::string render_default(Dialect d, const Default& value);
std::string quote_literal(Dialect d, std::string_view value);

// 名前が同じ index や FK を足す。ORM の命名と違う名前は警告する。
void add_index(Report& r, Table& t, const std::vector<std::string>& columns, bool unique, const std::string& name);
void add_foreign_key(Report& r, Table& t, const std::string& column, const std::string& ref_table, const std::string& ref_column, OnDelete on_delete, const std::string& name);
Table* find(Report& r, std::string_view table);
Column* find(Table& t, std::string_view column);
void warn(Report& r, const std::string& what, std::string_view table, std::string_view name = {});
// warn して、lost にも入れる。
void lose(Report& r, const std::string& what, std::string_view table, std::string_view name = {});

} // namespace detail
} // namespace orm::introspect
