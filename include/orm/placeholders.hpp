// `?` を PostgreSQL の `$n` に置き換える。文字列・識別子・コメント内は触らない。`??` は `?` そのもの。
#pragma once
#include <cctype>
#include <string>
#include <string_view>

namespace orm {

inline std::string to_dollar_placeholders(std::string_view s) {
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
  while(i < s.size()) {
    const char c = s[i];
    const char d = i + 1 < s.size() ? s[i + 1] : '\0';
    if(c == '\'' || c == '"') {
      // E'...' はバックスラッシュエスケープがある。
      const bool esc = c == '\'' && i > 0 && (s[i - 1] == 'E' || s[i - 1] == 'e');
      std::size_t j = i + 1;
      while(j < s.size() && s[j] != c) j += (esc && s[j] == '\\') ? 2 : 1;
      copy_to(j + 1);
    } else if(c == '-' && d == '-') {
      copy_to(after("\n", i + 2));
    } else if(c == '/' && d == '*') {
      copy_to(after("*/", i + 2));
    } else if(c == '$' && (i == 0 || !(std::isalnum((unsigned char)s[i - 1]) || s[i - 1] == '_'))) {
      std::size_t j = i + 1;
      while(j < s.size() && (std::isalpha((unsigned char)s[j]) || s[j] == '_')) ++j;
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
