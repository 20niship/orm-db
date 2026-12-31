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
struct[[= orm::table("rel_TeamLabel")]] TeamLabel { // NULL を許す unique 列を参照する
  [[ = orm::primary_key, = orm::references(^^Team::code), = orm::max_length(64) ]] std::string team;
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
  test::drop_tables(
    db, {"rel_Follow", "rel_UserTag", "rel_Tag", "rel_User", "rel_DocLabel", "rel_TeamLabel", "rel_Doc", "rel_Label", "rel_Book", "rel_Author", "rel_Member", "rel_Team", "_orm_migrations"});
  const auto dir = test::temp("relation_" + label);
  const auto schema = orm::schema_of<User, Tag, UserTag, Follow, n::Author, n::Book, n::Team, n::Member, n::Doc, n::Label, n::DocLabel, n::TeamLabel>();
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
      // 分割して読んでも結果は欠けない。
      CHECK(db.related<^^UserTag::user_id, ^^UserTag::tag_id>(users).size() == 600);

      // 相手が 500 件を超える場合も同じ。
      db.insert_many(std::vector<Tag>(600, Tag{0, "m"}));
      db.transaction([&] {
        for(auto& t : db.from<Tag>().where(col<^^Tag::name> == "m").all()) db.insert(UserTag{users[1].id, t.id, {}});
      });
      CHECK(count_for({users[1]}) == 3);
      CHECK(db.related<^^UserTag::user_id, ^^UserTag::tag_id>(std::vector{users[1]}).at(users[1].id).size() == 601);

      // 起点が重複しても結果は増えない。関連のないキーは含まない。
      const User unknown{users.back().id + 100, "", ""};
      const auto tags = db.related<^^UserTag::user_id, ^^UserTag::tag_id>(std::vector{users[0], users[0], unknown});
      CHECK(tags.size() == 1);
      CHECK(names(tags.at(users[0].id)) == Names{"x", "y"});
    }
  }
}

TEST_CASE("connect は重複を無視し、disconnect は指定した関連だけを消す") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto a = db.insert(User{0, "a@example.com", "a"});
      const auto b = db.insert(User{0, "b@example.com", "b"});
      const auto x = db.insert(Tag{0, "x"});
      const auto y = db.insert(Tag{0, "y"});

      db.connect<^^UserTag::user_id, ^^UserTag::tag_id>(a, x);
      db.connect<^^UserTag::user_id, ^^UserTag::tag_id>(a, x);
      db.connect<^^UserTag::user_id, ^^UserTag::tag_id>(a, y);
      db.connect<^^UserTag::user_id, ^^UserTag::tag_id>(b, x);
      CHECK(db.from<UserTag>().count() == 3);
      // 中間テーブルの追加の列は DB の DEFAULT になる。
      CHECK(db.from<UserTag>().first()->weight == 7);
      // 重複は PostgreSQL の transaction も失敗させない。
      db.transaction([&] {
        db.connect<^^UserTag::user_id, ^^UserTag::tag_id>(a, x);
        db.connect<^^UserTag::user_id, ^^UserTag::tag_id>(b, y);
      });
      CHECK(db.from<UserTag>().count() == 4);

      // 逆向きも読める。
      const auto users = db.related<^^UserTag::tag_id, ^^UserTag::user_id>(std::vector{x});
      CHECK(names(users.at(x.id)) == Names{"a", "b"});

      CHECK(db.disconnect<^^UserTag::user_id, ^^UserTag::tag_id>(a, x) == 1);
      CHECK(db.disconnect<^^UserTag::user_id, ^^UserTag::tag_id>(a, x) == 0);
      CHECK(db.from<UserTag>().count() == 3);
      CHECK(db.from<User>().count() == 2);
      CHECK(db.from<Tag>().count() == 2);
    }
  }
}

TEST_CASE("存在しない行への connect は ForeignKeyViolation で、何も残らない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto a = db.insert(User{0, "a@example.com", "a"});
      const auto x = db.insert(Tag{0, "x"});
      const User no_user{a.id + 100, "", ""};
      const Tag no_tag{x.id + 100, ""};
      CHECK_THROWS_AS((db.connect<^^UserTag::user_id, ^^UserTag::tag_id>(a, no_tag)), orm::ForeignKeyViolation);
      CHECK_THROWS_AS((db.connect<^^UserTag::user_id, ^^UserTag::tag_id>(no_user, x)), orm::ForeignKeyViolation);
      // transaction の中では先の connect も戻る。
      CHECK_THROWS_AS(db.transaction([&] {
        db.connect<^^UserTag::user_id, ^^UserTag::tag_id>(a, x);
        db.connect<^^UserTag::user_id, ^^UserTag::tag_id>(a, no_tag);
      }),
                      orm::ForeignKeyViolation);
      CHECK(db.from<UserTag>().count() == 0);
      CHECK(db.disconnect<^^UserTag::user_id, ^^UserTag::tag_id>(no_user, no_tag) == 0);
    }
  }
}

TEST_CASE("同じテーブル同士の多対多は向きを区別する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto a = db.insert(User{0, "a@example.com", "a"});
      const auto b = db.insert(User{0, "b@example.com", "b"});
      db.connect<^^Follow::follower_id, ^^Follow::followee_id>(a, b);
      const auto following = db.related<^^Follow::follower_id, ^^Follow::followee_id>(std::vector{a, b});
      CHECK(following.size() == 1);
      CHECK(names(following.at(a.id)) == Names{"b"});
      const auto followers = db.related<^^Follow::followee_id, ^^Follow::follower_id>(std::vector{a, b});
      CHECK(followers.size() == 1);
      CHECK(names(followers.at(b.id)) == Names{"a"});
      CHECK(db.disconnect<^^Follow::follower_id, ^^Follow::followee_id>(b, a) == 0);
      CHECK(db.disconnect<^^Follow::follower_id, ^^Follow::followee_id>(a, b) == 1);
    }
  }
}

TEST_CASE("文字列キーの関連は injection 文字列でも値として扱う") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const n::Doc doc{"'; DROP TABLE \"rel_Doc\"; --"};
      const n::Label label{"x' OR '1'='1"}, safe{"safe"};
      db.insert(doc);
      db.insert(label);
      db.insert(safe);
      db.connect<^^n::DocLabel::doc, ^^n::DocLabel::label>(doc, label);
      db.connect<^^n::DocLabel::doc, ^^n::DocLabel::label>(doc, safe);
      const auto labels = db.related<^^n::DocLabel::doc, ^^n::DocLabel::label>(std::vector{doc});
      CHECK(labels.at(doc.slug).size() == 2);
      CHECK(db.disconnect<^^n::DocLabel::doc, ^^n::DocLabel::label>(doc, label) == 1);
      CHECK(db.from<n::DocLabel>().count() == 1);
      CHECK(db.from<n::Doc>().count() == 1);
    }
  }
}

TEST_CASE("NULL を許す unique 列を参照する多対多は、キーが NULL の行を無視する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto red = db.insert(n::Team{0, "red"});
      const auto none = db.insert(n::Team{0, {}});
      const n::Label label{"l"};
      db.insert(label);
      db.connect<^^n::TeamLabel::team, ^^n::TeamLabel::label>(red, label);
      const auto labels = db.related<^^n::TeamLabel::team, ^^n::TeamLabel::label>(std::vector{red, none});
      CHECK(labels.size() == 1);
      CHECK(labels.at("red").size() == 1);
      const auto teams = db.related<^^n::TeamLabel::label, ^^n::TeamLabel::team>(std::vector{label});
      CHECK(teams.at("l").at(0).id == red.id);
      CHECK_THROWS_AS((db.connect<^^n::TeamLabel::team, ^^n::TeamLabel::label>(none, label)), orm::Error);
      CHECK(db.disconnect<^^n::TeamLabel::team, ^^n::TeamLabel::label>(none, label) == 0);
      CHECK(db.from<n::TeamLabel>().count() == 1);
    }
  }
}

TEST_CASE("create_with は親のキーを子に入れて返し、子が持っていた FK は使わない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      const auto other = db.insert(n::Author{0, "other@example.com"});
      const std::string evil = "'); DROP TABLE \"rel_Author\"; --";
      const auto [author, books] = db.create_with<^^n::Book::author_id>(n::Author{0, evil}, {n::Book{0, other.id, "first"}, n::Book{0, 0, evil}});
      CHECK(author.id > other.id);
      CHECK(author.email == evil);
      REQUIRE(books.size() == 2);
      for(auto& b : books) {
        CHECK(b.id != 0);
        CHECK(b.author_id == author.id);
      }
      CHECK(books[1].title == evil);
      CHECK(db.from<n::Book>().where(col<^^n::Book::author_id> == author.id).count() == 2);
      CHECK(db.from<n::Book>().where(col<^^n::Book::author_id> == other.id).count() == 0);
      CHECK(db.from<n::Author>().count() == 2);

      const auto [alone, none] = db.create_with<^^n::Book::author_id>(n::Author{0, "alone@example.com"}, {});
      CHECK(alone.id != 0);
      CHECK(none.empty());
    }
  }
}

TEST_CASE("create_with は子の失敗で親も rollback する") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      // 3 件目が一意制約に違反する。
      const std::vector<n::Book> duplicated{{0, 0, "a"}, {0, 0, "b"}, {0, 0, "a"}};
      CHECK_THROWS_AS(db.create_with<^^n::Book::author_id>(n::Author{0, "a@example.com"}, duplicated), orm::UniqueViolation);
      CHECK_FALSE(db.in_transaction());
      CHECK(db.from<n::Author>().count() == 0);
      CHECK(db.from<n::Book>().count() == 0);

      // 親が重複すれば子は入らない。
      db.insert(n::Author{0, "taken@example.com"});
      CHECK_THROWS_AS(db.create_with<^^n::Book::author_id>(n::Author{0, "taken@example.com"}, {n::Book{0, 0, "a"}}), orm::UniqueViolation);
      CHECK(db.from<n::Book>().count() == 0);

      // 外側の transaction の中では、create_with の分だけが戻る。
      db.transaction([&] {
        db.insert(n::Author{0, "kept@example.com"});
        CHECK_THROWS_AS(db.create_with<^^n::Book::author_id>(n::Author{0, "b@example.com"}, duplicated), orm::UniqueViolation);
      });
      CHECK(db.from<n::Author>().count() == 2);
      CHECK(db.from<n::Book>().count() == 0);

      // 外側が rollback すれば、成功した create_with も戻る。
      CHECK_THROWS_AS(db.transaction([&] {
        db.create_with<^^n::Book::author_id>(n::Author{0, "c@example.com"}, {n::Book{0, 0, "a"}});
        throw orm::Error("abort");
      }),
                      orm::Error);
      CHECK(db.from<n::Author>().count() == 2);
      CHECK(db.from<n::Book>().count() == 0);
    }
  }
}

TEST_CASE("create_with は親の参照先が NULL なら例外にして何も残さない") {
  for(const auto& backend : test::backends()) {
    SUBCASE(backend.name) {
      orm::Db db(backend.connect());
      reset(db, backend.name);
      CHECK_THROWS_AS(db.create_with<^^n::Member::team_code>(n::Team{0, {}}, {n::Member{0, {}}}), orm::Error);
      CHECK(db.from<n::Team>().count() == 0);
      CHECK(db.from<n::Member>().count() == 0);
      const auto [team, members] = db.create_with<^^n::Member::team_code>(n::Team{0, "red"}, {n::Member{0, {}}});
      CHECK(members.at(0).team_code == "red");
    }
  }
}
