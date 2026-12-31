// insert が DB の補完した値を返す (4-5)。
#include "orm/migrate.hpp"
#include "test_catalog.hpp"

namespace {

struct Ticket {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(32) ]] std::string name;
  [[= orm::default_sql("'open'")]] std::optional<std::string> state;
  [[= orm::default_sql("5")]] std::optional<int> priority;
};
struct Slot {
  [[= orm::primary_key]] std::int64_t room;
  [[= orm::primary_key]] std::int64_t hour;
  [[= orm::default_sql("'free'")]] std::optional<std::string> owner;
};

} // namespace

TEST_CASE("insert は DEFAULT に任せた列の値を返す") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      test::Migrations m(db, "insert_default", {"Ticket", "Slot"});
      m.step("a", orm::schema_of<Ticket, Slot>());

      const auto a = db.insert(Ticket{0, "a", std::nullopt, std::nullopt});
      CHECK(a.id > 0);
      CHECK(a.state == "open");
      CHECK(a.priority == 5);
      const auto b = db.insert(Ticket{0, "b'; DROP TABLE Ticket; --", "closed", std::nullopt});
      CHECK(b.id != a.id);
      CHECK(b.name == "b'; DROP TABLE Ticket; --");
      CHECK(b.state == "closed");
      CHECK(b.priority == 5);
      const auto slot = db.insert(Slot{3, 9, std::nullopt});
      CHECK(slot.owner == "free");
      CHECK(slot.room == 3);

      // 失敗した insert は例外になり、transaction の中なら外側はそのまま続けられる。
      db.transaction([&] {
        db.insert(Ticket{0, "c", std::nullopt, std::nullopt});
        CHECK_THROWS_AS(db.transaction([&] { db.insert(Ticket{0, "a", std::nullopt, std::nullopt}); }), orm::UniqueViolation);
        CHECK(db.insert(Ticket{0, "d", std::nullopt, std::nullopt}).state == "open");
      });
      CHECK_FALSE(db.in_transaction());
      CHECK(db.from<Ticket>().count() == 4);
    }
  }
}
