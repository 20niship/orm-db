// 有効な driver を link し、公開ヘッダだけで使えることを確認する。DB サーバーには接続しない。
#include <cstdio>
#include <string>

#include "orm/async.hpp"
#include "orm/db.hpp"
#include "orm/introspect/codegen.hpp"
#include "orm/migrate.hpp"
#ifdef ORM_WITH_SQLITE
#include "drv/sqlite/driver.hpp"
#endif
#ifdef ORM_WITH_POSTGRES
#include "drv/postgres/driver.hpp"
#endif
#ifdef ORM_WITH_MYSQL
#include "drv/mysql/driver.hpp"
#endif

struct Item {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  std::string name;
};

// 接続に失敗することで、driver と client library が link されていることを確かめる。
template <class F> bool refuses(const F& connect) {
  try {
    connect();
  } catch(const orm::ConnectionError&) {
    return true;
  }
  return false;
}

int main() {
  int drivers = 0;
#ifdef ORM_WITH_SQLITE
  orm::Db db(orm::sqlite(":memory:"));
  for(const auto& sql : orm::migrate::diff({}, orm::schema_of<Item>(), db.dialect()).statements) db.run(sql);
  db.insert(Item{0, "a"});
  if(db.from<Item>().count() != 1) return 1;
  ++drivers;
#endif
#ifdef ORM_WITH_POSTGRES
  if(!refuses([] { orm::postgres("host=127.0.0.1 port=1 connect_timeout=2"); })) return 2;
  ++drivers;
#endif
#ifdef ORM_WITH_MYSQL
  if(!refuses([] { orm::mysql({.host = "127.0.0.1", .user = "x", .password = "", .database = "x", .port = 1, .unix_socket = "", .ssl_ca = ""}); })) return 3;
  ++drivers;
#endif
  std::printf("orm consumer ok (%d drivers)\n", drivers);
}
