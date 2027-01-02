// 接続ごとの prepared statement の LRU。driver だけが使う。
#pragma once
#include <cstddef>
#include <list>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace orm::detail {

// T は破棄すると statement を解放する型 (unique_ptr)。
template <class T> class StmtCache {
public:
  static constexpr std::size_t default_capacity = 64;

  // SQL 文の長さの合計の上限。大きな bulk insert でサーバーのメモリを使い続けないようにする。
  static constexpr std::size_t max_bytes = std::size_t{1} << 20;

  bool accepts(std::string_view sql) const { return capacity_ != 0 && sql.size() <= max_bytes / 4; }

  // 返すポインタは、次の put / erase / clear まで有効。
  T* find(std::string_view sql) {
    const auto it = index_.find(sql);
    if(it == index_.end()) return nullptr;
    items_.splice(items_.begin(), items_, it->second);
    return &it->second->second;
  }

  // accepts(sql) が true で、まだ登録していない文に使う。
  T* put(std::string_view sql, T value) {
    while(!items_.empty() && (items_.size() >= capacity_ || bytes_ + sql.size() > max_bytes)) drop(std::prev(items_.end()));
    items_.emplace_front(std::string(sql), std::move(value));
    index_.emplace(items_.front().first, items_.begin());
    bytes_ += sql.size();
    return &items_.front().second;
  }

  // 実行中の文は取り出して使う。実行中の再入や追い出しで、使っている statement が壊れないようにする。
  std::optional<T> take(std::string_view sql) {
    const auto it = index_.find(sql);
    if(it == index_.end()) return std::nullopt;
    std::optional<T> out(std::move(it->second->second));
    drop(it->second);
    return out;
  }

  // 実行が終わった文を戻す。destructor から呼べる。戻せなければ value を破棄する。
  void give_back(std::string_view sql, T value) noexcept {
    try {
      if(accepts(sql) && !index_.contains(sql)) put(sql, std::move(value));
    } catch(...) {
    }
  }

  void erase(std::string_view sql) {
    if(const auto it = index_.find(sql); it != index_.end()) drop(it->second);
  }

  void clear() {
    index_.clear();
    items_.clear();
    bytes_ = 0;
  }

  void set_capacity(std::size_t capacity) {
    capacity_ = capacity;
    clear();
  }

private:
  using Items = std::list<std::pair<std::string, T>>;

  void drop(typename Items::iterator it) {
    bytes_ -= it->first.size();
    index_.erase(it->first);
    items_.erase(it);
  }

  Items items_;
  std::unordered_map<std::string_view, typename Items::iterator> index_; // key は items_ の文字列を指す
  std::size_t capacity_ = default_capacity, bytes_ = 0;
};

} // namespace orm::detail
