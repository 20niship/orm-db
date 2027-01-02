// 値・エラー・生SQL・ドライバ境界。DB ライブラリには依存しない。
#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "orm/error.hpp"

namespace orm {

using Blob = std::vector<std::byte>;
// 固定小数点数 (value / 10^scale)。SQLite は value を整数として、他の DB は 10 進の文字列として bind する。
struct Scaled {
  std::int64_t value;
  int scale;
  bool operator==(const Scaled&) const = default;
};
std::string to_string(Scaled v);
using Value = std::variant<std::monostate, std::int64_t, double, std::string, Blob, Scaled>;

struct Rows {
  std::vector<std::string> columns;
  std::vector<std::vector<Value>> rows;
  std::int64_t affected = 0;
  std::int64_t last_id = 0;
};

enum class Dialect { sqlite, postgres, mysql };

// 1 行ごとに呼ぶ。値は移動して持ち出してよい。中で同じ接続を使ってはいけない。
using RowSink = std::function<void(std::vector<Value>&)>;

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
UnsafeSql unsafe_sql(std::string text);

// プレースホルダは全 DB 共通で `?`。1 回の exec で実行できるのは 1 文のみ。
// Driver はスレッドセーフではない。スレッドごとに 1 接続 (orm::Pool) を使う。
struct Driver {
  virtual ~Driver() = default;
  virtual Rows exec(std::string_view sql, std::span<const Value> params = {}) = 0;
  // 行を Rows にためず、1 行ずつ sink に渡す。戻り値の rows は空。
  virtual Rows exec_each(std::string_view sql, std::span<const Value> params, const RowSink& sink) {
    Rows out = exec(sql, params);
    for(auto& row : out.rows) sink(row);
    out.rows.clear();
    return out;
  }
  virtual Dialect dialect() const = 0;
  virtual bool ok() const { return true; }
  // transaction の中で DB 側がそれを勝手に rollback したら false。
  virtual bool tx_active() const { return true; }
  // 接続に transaction が開いたままなら true (生SQL の BEGIN を含む)。Pool はその接続を捨てる。
  virtual bool tx_open() const { return false; }
  // 1 文の実行時間の上限。0 なら無制限。
  virtual void set_statement_timeout(std::chrono::milliseconds) { throw Error("statement timeout is not supported by this driver"); }
  // 引数のある文の prepared statement を接続ごとに再利用する数。0 で無効。
  virtual void set_statement_cache(std::size_t) {}
  // 1 文で bind できる値の数の上限。
  virtual std::size_t max_params() const { return 65535; }
  // MySQL の upsert で挿入しようとした行を別名で参照する (8.0.19 以降)。false なら VALUES(col)。
  virtual bool upsert_row_alias() const { return false; }
};

std::string quote_ident(Dialect d, std::string_view name);

namespace detail {
// 長さを int で受け取る C API に渡す前に検査する。切り詰めて渡さない。
inline int int_length(std::size_t n) {
  if(n > static_cast<std::size_t>(std::numeric_limits<int>::max())) throw Error("length exceeds INT_MAX");
  return static_cast<int>(n);
}
} // namespace detail

} // namespace orm
