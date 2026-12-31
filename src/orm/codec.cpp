#include "orm/codec.hpp"

#include <format>

namespace orm::detail {
namespace {

using std::chrono::microseconds;

// 先頭の n 桁を読んで取り除く。
int digits(std::string_view& s, std::size_t n) {
  if(s.size() < n) throw Error("invalid date/time text");
  int v = 0;
  for(std::size_t i = 0; i < n; ++i) {
    if(s[i] < '0' || s[i] > '9') throw Error("invalid date/time text");
    v = v * 10 + (s[i] - '0');
  }
  s.remove_prefix(n);
  return v;
}
bool skip(std::string_view& s, char c) {
  if(s.empty() || s.front() != c) return false;
  s.remove_prefix(1);
  return true;
}
void expect(std::string_view& s, char c) {
  if(!skip(s, c)) throw Error("invalid date/time text");
}

std::chrono::year_month_day checked(std::chrono::year_month_day d) {
  // 全 DB で扱える年の範囲。
  if(!d.ok() || int(d.year()) < 1 || int(d.year()) > 9999) throw Error("invalid date");
  return d;
}
std::chrono::year_month_day take_date(std::string_view& s) {
  const int y = digits(s, 4);
  expect(s, '-');
  const int m = digits(s, 2);
  expect(s, '-');
  const int d = digits(s, 2);
  return checked({std::chrono::year(y), std::chrono::month(m), std::chrono::day(d)});
}
microseconds take_time(std::string_view& s) {
  const int h = digits(s, 2);
  expect(s, ':');
  const int m = digits(s, 2);
  expect(s, ':');
  const int sec = digits(s, 2);
  if(h > 23 || m > 59 || sec > 59) throw Error("invalid time");
  int us = 0;
  if(skip(s, '.')) { // PostgreSQL は末尾の 0 を省く。
    int scale = 100000;
    do {
      if(!scale) throw Error("time precision is finer than microseconds");
      us += digits(s, 1) * scale;
      scale /= 10;
    } while(!s.empty() && s.front() >= '0' && s.front() <= '9');
  }
  return std::chrono::hours(h) + std::chrono::minutes(m) + std::chrono::seconds(sec) + microseconds(us);
}
void end(std::string_view s) {
  if(!s.empty()) throw Error("invalid date/time text");
}

} // namespace

std::string format_date(std::chrono::year_month_day d) {
  checked(d);
  return std::format("{:04}-{:02}-{:02}", int(d.year()), unsigned(d.month()), unsigned(d.day()));
}

std::string format_time(microseconds t) {
  if(t < microseconds(0) || t >= std::chrono::days(1)) throw Error("time of day must be in [00:00, 24:00)");
  const auto us = t.count() % 1000000, s = t.count() / 1000000;
  std::string out = std::format("{:02}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60);
  if(us) out += std::format(".{:06}", us);
  return out;
}

std::string format_datetime(microseconds since_epoch) {
  const auto days = std::chrono::floor<std::chrono::days>(since_epoch);
  // year_month_day に変換できない巨大な値は先に弾く。
  if(days.count() < -1000000 || days.count() > 3000000) throw Error("invalid date");
  return format_date(std::chrono::sys_days(days)) + " " + format_time(since_epoch - days);
}

std::chrono::year_month_day parse_date(std::string_view s) {
  const auto d = take_date(s);
  end(s);
  return d;
}

microseconds parse_time(std::string_view s) {
  const auto t = take_time(s);
  end(s);
  return t;
}

microseconds parse_datetime(std::string_view s, bool zone) {
  const auto d = take_date(s);
  if(!skip(s, 'T')) expect(s, ' ');
  const auto t = take_time(s);
  if(zone && (s == "+00" || s == "+00:00" || s == "Z")) s = {};
  end(s);
  return std::chrono::sys_days(d).time_since_epoch() + t;
}

} // namespace orm::detail
