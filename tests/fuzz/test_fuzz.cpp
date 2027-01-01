// T-27: 固定 seed の乱数と変異入力を parser に与える。ASan / UBSan の下で実行して、落ちないことを確認する。
// GCC 16 は -fsanitize=fuzzer を受け付けないので、coverage は使わない。
// ORM_FUZZ_ITERATIONS (1 parser あたりの回数) と ORM_FUZZ_SEED を指定すると、長く、または別の入力で実行できる。
#include <doctest/doctest.h>

#include <cstdlib>
#include <random>

#include "drv/postgres/placeholders.hpp"
#include "orm/introspect/codegen.hpp"
#include "orm/migrate/diff.hpp"
#include "orm/migrate/snapshot.hpp"

namespace {

std::uint64_t env_number(const char* name, std::uint64_t fallback) {
  const char* v = std::getenv(name);
  return v ? std::strtoull(v, nullptr, 10) : fallback;
}

using Words = std::vector<std::string>;

// seeds を切り貼りし、dictionary の語と任意の byte を混ぜた入力を f に渡す。
template <class F> void fuzz(const Words& seeds, const Words& dictionary, const F& f) {
  const std::uint64_t seed = env_number("ORM_FUZZ_SEED", 1), iterations = env_number("ORM_FUZZ_ITERATIONS", 20000);
  std::mt19937_64 random(seed);
  const auto below = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
  for(std::uint64_t n = 0; n < iterations; ++n) {
    std::string input = below(16) ? seeds[below(seeds.size())] : std::string();
    for(std::size_t edits = 1 + below(8); edits > 0; --edits) {
      const std::size_t at = below(input.size() + 1);
      switch(below(6)) {
        case 0: input.insert(at, 1, static_cast<char>(below(256))); break;
        case 1: input.insert(at, dictionary[below(dictionary.size())]); break;
        case 2: input.erase(at, 1 + below(8)); break;
        case 3: input.resize(at); break;
        case 4: input.insert(at, seeds[below(seeds.size())]); break;
        default:
          if(at < input.size()) input[at] = static_cast<char>(input[at] ^ (1 << below(8)));
      }
    }
    if(input.size() > 4096) input.resize(4096);
    INFO("ORM_FUZZ_SEED=", seed, " iteration=", n);
    f(input);
  }
}

// 終端の NUL がない、ちょうどの大きさの buffer にする (範囲外の読み取りを ASan で検出する)。
struct Exact {
  std::vector<char> bytes;
  explicit Exact(const std::string& s) : bytes(s.begin(), s.end()) {}
  std::string_view view() const { return {bytes.data(), bytes.size()}; }
};

// orm::Error 以外の例外はテストの失敗にする。受け付けたら true。
template <class F> bool accepted(const F& f) {
  try {
    f();
    return true;
  } catch(const orm::Error&) {
    return false;
  }
}

const Words sql_words = {"?",  "??", "'", "\"", "`", "[", "]",  "E'",  "\\",       "--",    "/*",         "*/",         "$", "$$", "$tag$", "$1", "\n",
                         "\r", "::", "(", ")",  ",", "=", "IN", "ANY", "_utf8mb4", "ARRAY", "IS NULL OR", "json_valid", "-", "+",  ".",     "0",  "9223372036854775808",
                         "é"};

} // namespace

TEST_CASE("fuzz: ? から $n への変換") {
  fuzz({"SELECT * FROM \"t?\" WHERE a = ? AND b = '?' /* /* ? */ */ -- ?\n AND c = $q$?$q$", "SELECT E'\\'?' || ??", "$a1$ ? $a1$ ?"}, sql_words, [](const std::string& input) {
    const Exact exact(input);
    const std::string out = orm::to_dollar_placeholders(exact.view());
    REQUIRE(out.size() <= input.size() * 6 + 8);
    if(input.find('?') == std::string::npos) REQUIRE(out == input);
  });
}

TEST_CASE("fuzz: introspection の SQL の分解と DEFAULT") {
  fuzz({"status IN ('a','b')", "((\"status\")::text = ANY ((ARRAY['a'::character varying, 'b'])::text[]))", "`x` is null or json_valid(`x`)", "'-12.50'::numeric", "(_utf8mb4'it\\'s')",
        "CURRENT_TIMESTAMP(6)", "[a b] >= -1.5"},
       sql_words, [](const std::string& input) {
         const Exact exact(input);
         for(const auto d : {orm::Dialect::sqlite, orm::Dialect::postgres, orm::Dialect::mysql}) {
           using namespace orm::introspect::detail;
           const auto tokens = tokenize(exact.view(), d);
           enum_values(tokens, "status");
           is_json_check(tokens, "x");
           for(const bool numeric : {false, true})
             if(const auto def = parse_default(d, exact.view(), numeric); def && def->kind != Default::none) {
               // 書き出した DEFAULT を読み直すと、同じ値になる。
               CAPTURE(input);
               CAPTURE(numeric);
               CAPTURE(int(d));
               const auto again = parse_default(d, render_default(d, *def), numeric);
               REQUIRE(again.has_value());
               REQUIRE(again == def);
             }
         }
       });
}

TEST_CASE("fuzz: snapshot") {
  const orm::Schema schema{{"user",
                            {{.name = "id", .type = orm::Type::int64, .pk = true, .auto_inc = true},
                             {.name = "a \"b\"\n", .type = orm::Type::enumeration, .nullable = true, .def = "'x'", .values = {"x", "y z"}},
                             {.name = "price", .type = orm::Type::decimal, .index = true, .precision = 12, .scale = 2},
                             {.name = "boss", .type = orm::Type::int64, .ref_table = "user", .ref_column = "id", .on_delete = orm::OnDelete::set_null}},
                            {},
                            {{{"id", "price"}, true}}}};
  const std::string text = orm::migrate::serialize(schema);
  REQUIRE(orm::migrate::serialize(orm::migrate::parse(text)) == text);
  fuzz({text, "T \"t\"\nC \"c\" 5 0 1 0 0 0 0 \"\" \"\" \"\" 0\n", "V 2\nT \"t\"\nI 1 2 \"a\" \"b\"\n"},
       {"V ", "2", "3", "-1", "99999999999999999999", "18446744073709551615", "T ", "C ", "I ", "\"", "\\", " ", "\n", "0", "1"}, [](const std::string& input) {
         orm::Schema parsed;
         if(!accepted([&] { parsed = orm::migrate::parse(input); })) return;
         const std::string once = orm::migrate::serialize(parsed);
         REQUIRE(orm::migrate::serialize(orm::migrate::parse(once)) == once);
         // 読めた snapshot は、差分の計算に渡しても落ちない。
         for(const auto d : {orm::Dialect::sqlite, orm::Dialect::postgres, orm::Dialect::mysql}) {
           accepted([&] { orm::migrate::diff(parsed, {}, d); });
           accepted([&] { orm::migrate::diff({}, parsed, d); });
           accepted([&] { orm::migrate::diff(parsed, orm::Schema(parsed), d); });
           accepted([&] { orm::migrate::down_diff(parsed, orm::Schema{}, d); });
           accepted([&] { orm::migrate::down_diff({}, parsed, d); });
           // drift が snapshot を比べる経路と、pull の出力。
           accepted([&] { orm::introspect::compare(parsed, parsed, d); });
           accepted([&] {
             std::vector<std::string> warnings;
             orm::introspect::header(parsed, d, warnings);
           });
         }
       });
}

// fuzz が見つけた入力の回帰テスト。
TEST_CASE("壊れた snapshot は例外になる") {
  using orm::migrate::parse;
  const auto column = [](const std::string& type, const std::string& ref_column, const std::string& on_delete) {
    return "T \"t\"\nC \"id\" " + type + " 0 1 0 0 0 0 \"\" \"t\" \"" + ref_column + "\" " + on_delete + "\n";
  };
  CHECK_THROWS_AS(parse("V 2\n" + column("14", "id", "0 0 0 0")), orm::Error);
  CHECK_THROWS_AS(parse("V 2\n" + column("-1", "id", "0 0 0 0")), orm::Error);
  CHECK_THROWS_AS(parse("V 2\n" + column("2", "id", "4 0 0 0")), orm::Error);
  // 以下は読めるが、差分の計算で範囲外を読んでいた。
  for(const auto d : {orm::Dialect::sqlite, orm::Dialect::postgres, orm::Dialect::mysql}) {
    using orm::migrate::diff;
    CHECK_THROWS_AS(diff({}, parse("V 2\n" + column("2", "no such column", "0 0 0 0")), d), orm::Error);
    CHECK_THROWS_AS(diff(parse("V 2\nT \"t\"\nI 0 0\n"), {}, d), orm::Error);
    CHECK_THROWS_AS(diff({}, parse("V 2\nT \"t\"\nT \"t\"\n"), d), orm::Error);
  }
}

TEST_CASE("数値の列の \".0\" の DEFAULT は 0 になる") {
  using namespace orm::introspect::detail;
  for(const char* sql : {".0", "-.0", "'.00'"}) CHECK(parse_default(orm::Dialect::sqlite, sql, true)->value == "0");
}

TEST_CASE("fuzz: Uuid") {
  fuzz({"01234567-89ab-cdef-0123-456789ABCDEF", "00000000-0000-0000-0000-000000000000"}, {"-", "0", "f", "F", "g", " "}, [](const std::string& input) {
    const Exact exact(input);
    orm::Uuid u;
    if(!accepted([&] { u = orm::Uuid::parse(exact.view()); })) return;
    REQUIRE(u.str().size() == input.size());
    REQUIRE(orm::Uuid::parse(u.str()) == u);
  });
}

TEST_CASE("fuzz: Decimal") {
  fuzz({"0", "-12.3450", "99999999999999.9999", "1."}, {"-", "+", ".", "0", "9", "e", " ", "999999999999999999"}, [](const std::string& input) {
    const Exact exact(input);
    orm::Decimal<18, 4> a;
    if(accepted([&] { a = orm::Decimal<18, 4>::parse(exact.view()); })) REQUIRE(orm::Decimal<18, 4>::parse(a.str()) == a);
    orm::Decimal<18, 0> b;
    if(accepted([&] { b = orm::Decimal<18, 0>::parse(exact.view()); })) REQUIRE(orm::Decimal<18, 0>::parse(b.str()) == b);
    orm::Decimal<18, 18> c;
    if(accepted([&] { c = orm::Decimal<18, 18>::parse(exact.view()); })) REQUIRE(orm::Decimal<18, 18>::parse(c.str()) == c);
  });
}

TEST_CASE("fuzz: 日付と時刻") {
  using namespace orm::detail;
  fuzz({"2024-02-29", "23:59:59.999999", "1969-12-31 23:59:59.5+00", "0001-01-01T00:00:00Z", "9999-12-31 23:59:59+00:00"}, {"-", ":", ".", "T", " ", "Z", "+00", "0", "9"},
       [](const std::string& input) {
         const Exact exact(input);
         std::chrono::year_month_day date;
         if(accepted([&] { date = parse_date(exact.view()); })) REQUIRE(parse_date(format_date(date)) == date);
         std::chrono::microseconds time{};
         if(accepted([&] { time = parse_time(exact.view()); })) REQUIRE(parse_time(format_time(time)) == time);
         for(const bool zone : {false, true}) {
           std::chrono::microseconds at{};
           if(accepted([&] { at = parse_datetime(exact.view(), zone); })) REQUIRE(parse_datetime(format_datetime(at), zone) == at);
         }
       });
}
