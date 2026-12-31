// 信頼できない証明書のサーバーへの接続が失敗することを確認する。
// サーバー側の TLS が必要なので ORM_TEST_TLS を設定したときだけ実行する。
// ORM_TEST_{PG,MYSQL}_CA にサーバー証明書を署名した CA を指定すると、正しい CA での成功と、
// ORM_TEST_{PG,MYSQL}_WRONG_HOST (同じサーバーに届くが証明書にない名前) の拒否も確認する。
// 証明書は tls/gen_certs.sh で作る。
// tls/wrong_ca.pem はサーバー証明書と無関係な CA (秘密鍵は破棄済み)。
#include "test_util.hpp"

TEST_CASE("TLS: 信頼できない証明書と、ホスト名の違う証明書は拒否する") {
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
    if(const auto good = test::env("ORM_TEST_PG_CA"); !good.empty()) {
      const auto wrong = test::env("ORM_TEST_PG_WRONG_HOST");
      REQUIRE_FALSE(wrong.empty());
      const auto tls = " sslrootcert='" + good + "' sslmode=";
      CHECK_NOTHROW(orm::postgres(url + tls + "verify-full"));
      CHECK_NOTHROW(orm::postgres(url + " host=" + wrong + tls + "verify-ca")); // 届くことの確認
      CHECK_THROWS_WITH_AS(orm::postgres(url + " host=" + wrong + tls + "verify-full"), doctest::Contains("does not match host name"), orm::Error);
    } else {
      MESSAGE("ORM_TEST_PG_CA is not set: verify-full is skipped");
    }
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
    if(const auto good = test::env("ORM_TEST_MYSQL_CA"); !good.empty()) {
      config.ssl_ca = good;
      CHECK_NOTHROW(orm::mysql(config));
      config.host = test::env("ORM_TEST_MYSQL_WRONG_HOST");
      REQUIRE_FALSE(config.host.empty());
      config.ssl_ca.clear();
      CHECK_NOTHROW(orm::mysql(config)); // 届くことの確認
      config.ssl_ca = good;
      // MariaDB は "Validation of SSL server certificate failed"、MySQL は "SSL connection error"。
      CHECK_THROWS_WITH_AS(orm::mysql(config), doctest::Contains("SSL"), orm::Error);
    } else {
      MESSAGE("ORM_TEST_MYSQL_CA is not set: hostname verification is skipped");
    }
  }
#endif
}
