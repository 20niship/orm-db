// 例外の型。driver が各 DB のエラーコードから選ぶ。
#pragma once
#include <stdexcept>

namespace orm {

struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};
// 主キーか一意制約に違反した。
struct UniqueViolation : Error {
  using Error::Error;
};
struct ForeignKeyViolation : Error {
  using Error::Error;
};
// 直列化失敗、deadlock、lock 待ちの超過。transaction をやり直せば成功しうる。
struct SerializationFailure : Error {
  using Error::Error;
};
// 接続できないか、接続が切れた。
struct ConnectionError : Error {
  using Error::Error;
};

} // namespace orm
