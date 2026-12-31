// アプリに数行で組み込む CLI: generate <name> [--allow-destructive] | apply | rollback [--allow-data-loss] | status
// | pull <dir> | baseline [--allow-drift] | drift | seed
#pragma once
#include <filesystem>
#include <functional>
#include <memory>

#include "orm/db.hpp"

namespace orm::migrate {

struct CliOptions {
  std::filesystem::path dir = "migrations";
  // seed コマンドで呼ぶ。全体が 1 transaction で、例外を投げると何も残らない。
  // MySQL の DDL は暗黙に commit するので、ここでは行の操作だけを行う。
  std::function<void(Db&)> seed{};
};

namespace detail {
int run_cli(int argc, char** argv, const Schema& schema, Dialect d, const std::function<std::unique_ptr<Driver>()>& connect, const CliOptions& options);
} // namespace detail

template <class... Models> int cli(int argc, char** argv, Dialect d, const std::function<std::unique_ptr<Driver>()>& connect, const CliOptions& options = {}) {
  return detail::run_cli(argc, argv, schema_of<Models...>(), d, connect, options);
}
// migrations の場所だけを変える場合。
template <class... Models> int cli(int argc, char** argv, Dialect d, const std::function<std::unique_ptr<Driver>()>& connect, const std::filesystem::path& dir) {
  return cli<Models...>(argc, argv, d, connect, CliOptions{.dir = dir, .seed = {}});
}

} // namespace orm::migrate
