#include "drv/postgres/placeholders.hpp"

#include <cctype>

namespace orm {

std::string to_dollar_placeholders(std::string_view s) {
  std::string out;
  int n = 0;
  std::size_t i = 0;
  auto copy_to = [&](std::size_t end) {
    if(end > s.size()) end = s.size();
    out.append(s.substr(i, end - i));
    i = end;
  };
  auto after = [&](std::string_view token, std::size_t from) {
    const auto p = s.find(token, from);
    return p == s.npos ? s.size() : p + token.size();
  };
  // 識別子に使える byte (非 ASCII を含む)。
  auto ident = [](char ch) {
    const auto u = static_cast<unsigned char>(ch);
    return std::isalnum(u) || ch == '_' || u >= 0x80;
  };
  while(i < s.size()) {
    const char c = s[i];
    const char d = i + 1 < s.size() ? s[i + 1] : '\0';
    if(c == '\'' || c == '"') {
      // E'...' はバックスラッシュエスケープがある。LIKE'...' のように語が E で終わるだけのものは除く。
      const bool esc = c == '\'' && i > 0 && (s[i - 1] == 'E' || s[i - 1] == 'e') && (i == 1 || !(ident(s[i - 2]) || s[i - 2] == '$'));
      std::size_t j = i + 1;
      while(j < s.size() && s[j] != c) j += (esc && s[j] == '\\') ? 2 : 1;
      copy_to(j + 1);
    } else if(c == '-' && d == '-') {
      const auto p = s.find_first_of("\r\n", i + 2);
      copy_to(p == s.npos ? s.size() : p + 1);
    } else if(c == '/' && d == '*') {
      // PostgreSQL の block comment は入れ子にできる。
      std::size_t j = i + 2;
      for(int depth = 1; j < s.size() && depth > 0; ++j) {
        const auto pair = s.substr(j, 2);
        if(pair == "/*")
          ++depth, ++j;
        else if(pair == "*/")
          --depth, ++j;
      }
      copy_to(j);
    } else if(c == '$' && (i == 0 || !(ident(s[i - 1]) || s[i - 1] == '$'))) {
      // $tag$ の tag は識別子と同じ規則で、数字では始められない ($1 は placeholder)。
      std::size_t j = i + 1;
      if(j < s.size() && !std::isdigit(static_cast<unsigned char>(s[j])))
        while(j < s.size() && ident(s[j])) ++j;
      if(j < s.size() && s[j] == '$')
        copy_to(after(s.substr(i, j - i + 1), j + 1));
      else
        copy_to(i + 1);
    } else if(c == '?' && d == '?') {
      out += '?';
      i += 2;
    } else if(c == '?') {
      out += '$' + std::to_string(++n);
      ++i;
    } else {
      copy_to(i + 1);
    }
  }
  return out;
}

} // namespace orm
