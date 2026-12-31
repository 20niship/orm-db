// 信頼できない証明書のサーバーへの接続が失敗することを確認する。
// サーバー側の TLS が必要なので ORM_TEST_TLS を設定したときだけ実行する。
// tls/wrong_ca.pem はサーバー証明書と無関係な CA (秘密鍵は破棄済み)。
#include "test_util.hpp"

TEST_CASE("TLS: 信頼できない証明書は拒否する") {
  if(test::env("ORM_TEST_TLS").empty()) {
    MESSAGE("ORM_TEST_TLS is not set: skipped");
    return;
  }
  [[maybe_unused]] const auto ca = (std::filesystem::path(__FILE__).parent_path() / "tls" / "wrong_ca.pem").string();

#ifdef ORM_WITH_POSTGRES
  SUBCASE("postgres") {
    const auto url = test::env("ORM_TEST_PG"); // key=value 形式。後ろの指定が優先される。
    REQUIRE_FALSE(url.empty());
    CHECK_NOTHROW(orm::postgres(url));
    CHECK_THROWS_WITH_AS(orm::postgres(url + " sslmode=verify-ca sslrootcert='" + ca + "'"), doctest::Contains("certificate verify failed"), orm::Error);
  }
#endif
#ifdef ORM_WITH_MYSQL
  SUBCASE("mysql") {
    // unix socket は証明書を検証しないので TCP で接続する。
    orm::MysqlConfig config{.host = test::env("ORM_TEST_MYSQL_HOST", "127.0.0.1"),
                            .user = test::env("ORM_TEST_MYSQL_TLS_USER", test::env("ORM_TEST_MYSQL_USER").c_str()),
                            .password = test::env("ORM_TEST_MYSQL_TLS_PASSWORD", test::env("ORM_TEST_MYSQL_PASSWORD").c_str()),
                            .database = "orm_test",
                            .port = static_cast<unsigned>(std::stoul(test::env("ORM_TEST_MYSQL_PORT", "3306"))),
                            .unix_socket = {},
                            .ssl_ca = {}};
    CHECK_NOTHROW(orm::mysql(config)); // 認証情報が正しいことの確認
    config.ssl_ca = ca;
    // MariaDB は "self-signed certificate"、MySQL は "certificate verify failed"。
    CHECK_THROWS_WITH_AS(orm::mysql(config), doctest::Contains("certificate"), orm::Error);
  }
#endif
}
