// relation: 多対多 (related / connect / disconnect) と nested write (create_with)。
#include <algorithm>

#include "orm/migrate.hpp"
#include "test_util.hpp"

using orm::col;

namespace {

namespace n {
struct[[= orm::table("rel_Author")]] Author {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(64) ]] std::string email;
};
struct[[ = orm::table("rel_Book"), = orm::composite_unique("author_id,title") ]] Book {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[= orm::references(^^Author::id)]] std::int64_t author_id;
  [[= orm::max_length(64)]] std::string title;
};
struct[[= orm::table("rel_Team")]] Team {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(64) ]] std::optional<std::string> code;
};
struct[[= orm::table("rel_Member")]] Member {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::references(^^Team::code), = orm::max_length(64) ]] std::optional<std::string> team_code;
};
struct[[= orm::table("rel_Doc")]] Doc {
  [[ = orm::primary_key, = orm::max_length(64) ]] std::string slug;
};
struct[[= orm::table("rel_Label")]] Label {
  [[ = orm::primary_key, = orm::max_length(64) ]] std::string name;
};
struct[[= orm::table("rel_DocLabel")]] DocLabel {
  [[ = orm::primary_key, = orm::references(^^Doc::slug), = orm::max_length(64) ]] std::string doc;
  [[ = orm::primary_key, = orm::references(^^Label::name), = orm::max_length(64) ]] std::string label;
};
} // namespace n
struct[[= orm::table("rel_User")]] User {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  [[ = orm::unique, = orm::max_length(64) ]] std::string email;
  std::string name;
};
struct[[= orm::table("rel_Tag")]] Tag {
  [[ = orm::primary_key, = orm::auto_increment ]] std::int64_t id;
  std::string name;
};
struct[[= orm::table("rel_UserTag")]] UserTag {
  [[ = orm::primary_key, = orm::references(^^User::id, orm::OnDelete::cascade) ]] std::int64_t user_id;
  [[ = orm::primary_key, = orm::references(^^Tag::id, orm::OnDelete::cascade) ]] std::int64_t tag_id;
  [[= orm::default_sql("7")]] std::optional<int> weight;
};
struct[[= orm::table("rel_Follow")]] Follow { // 同じテーブル同士の多対多
  [[ = orm::primary_key, = orm::references(^^User::id) ]] std::int64_t follower_id;
  [[ = orm::primary_key, = orm::references(^^User::id) ]] std::int64_t followee_id;
};

void reset(orm::Db& db, const std::string& label) {
  test::drop_tables(db, {"rel_Follow", "rel_UserTag", "rel_Tag", "rel_User", "rel_DocLabel", "rel_Doc", "rel_Label", "rel_Book", "rel_Author", "rel_Member", "rel_Team", "_orm_migrations"});
  const auto dir = test::temp("relation_" + label);
  const auto schema = orm::schema_of<User, Tag, UserTag, Follow, n::Author, n::Book, n::Team, n::Member, n::Doc, n::Label, n::DocLabel>();
  orm::migrate::generate(dir, "init", schema, db.dialect());
  orm::migrate::apply(db, dir);
  std::filesystem::remove_all(dir);
}

template <class T> std::vector<std::string> names(const std::vector<T>& rows) {
  std::vector<std::string> out;
  for(auto& r : rows) out.push_back(r.name);
  std::ranges::sort(out);
  return out;
}
using Names = std::vector<std::string>;

} // namespace

TEST_CASE("related の SQL の回数は行数に比例しない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      std::vector<User> rows;
      for(int i = 0; i < 600; ++i) rows.push_back(User{0, std::to_string(i) + "@example.com", "u"});
      db.insert_many(rows);
      const auto users = db.from<User>().order_by(col<^^User::id>.asc()).all();
      REQUIRE(users.size() == 600);
      const auto x = db.insert(Tag{0, "x"});
      const auto y = db.insert(Tag{0, "y"});
      db.transaction([&] {
        for(auto& u : users) db.insert(UserTag{u.id, x.id, {}});
        db.insert(UserTag{users[0].id, y.id, {}});
      });

      int queries = 0;
      db.on_query = [&](const orm::QueryEvent&) { ++queries; };
      const auto count_for = [&](const std::vector<User>& sources) {
        queries = 0;
        db.related<^^UserTag::user_id, ^^UserTag::tag_id>(sources);
        return queries;
      };
      CHECK(count_for({}) == 0);
      CHECK(count_for({users[0]}) == 2);
      CHECK(count_for({users.begin(), users.begin() + 500}) == 2);
      CHECK(count_for(users) == 3); // 500 件ずつ

      // 起点が重複しても結果は増えない。関連のないキーは含まない。
      const User unknown{users.back().id + 100, "", ""};
      const auto tags = db.related<^^UserTag::user_id, ^^UserTag::tag_id>(std::vector{users[0], users[0], unknown});
      CHECK(tags.size() == 1);
      CHECK(names(tags.at(users[0].id)) == Names{"x", "y"});
    }
  }
}
