// 値・エラー・生SQL・ドライバ境界。DB ライブラリには依存しない。
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace orm {

struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};

using Blob = std::vector<std::byte>;
using Value = std::variant<std::monostate, std::int64_t, double, std::string, Blob>;

struct Rows {
  std::vector<std::string> columns;
  std::vector<std::vector<Value>> rows;
  std::int64_t affected = 0;
  std::int64_t last_id = 0;
};

enum class Dialect { sqlite, postgres, mysql };

// 生SQL。コンパイル時定数からしか作れないので、実行時の入力を連結した文字列は渡せない。
class Sql {
public:
  consteval Sql(const char* text) : text_(text) {}
  std::string_view text() const { return text_; }

private:
  std::string_view text_;
};

// 実行時に組み立てた SQL を渡す唯一の入口。レビューで grep できるよう名前を目立たせる。
struct UnsafeSql {
  std::string text;
};
inline UnsafeSql unsafe_sql(std::string text) {
  return {std::move(text)};
}

// プレースホルダは全 DB 共通で `?`。1 回の exec で実行できるのは 1 文のみ。
// Driver はスレッドセーフではない。スレッドごとに 1 接続 (orm::Pool) を使う。
struct Driver {
  virtual ~Driver() = default;
  virtual Rows exec(std::string_view sql, std::span<const Value> params = {}) = 0;
  virtual Dialect dialect() const = 0;
  virtual bool ok() const { return true; }
};

inline std::string quote_ident(Dialect d, std::string_view name) {
  const char q = d == Dialect::mysql ? '`' : '"';
  std::string out(1, q);
  for(char c : name) {
    if(c == '\0') throw Error("identifier contains NUL");
    out += c;
    if(c == q) out += q;
  }
  out += q;
  return out;
}

} // namespace orm
