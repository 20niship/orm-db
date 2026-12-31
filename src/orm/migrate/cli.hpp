// アプリに数行で組み込む CLI: generate <name> [--allow-destructive] | apply | rollback [--allow-data-loss] | status
// | pull <dir> | baseline [--allow-drift] | drift
#pragma once
#include <filesystem>
#include <functional>
#include <memory>

#include "orm/schema.hpp"

namespace orm::migrate {

namespace detail {
int run_cli(int argc, char** argv, const Schema& schema, Dialect d, const std::function<std::unique_ptr<Driver>()>& connect, const std::filesystem::path& dir);
} // namespace detail

template <class... Models> int cli(int argc, char** argv, Dialect d, const std::function<std::unique_ptr<Driver>()>& connect, const std::filesystem::path& dir = "migrations") {
  return detail::run_cli(argc, argv, schema_of<Models...>(), d, connect, dir);
}

} // namespace orm::migrate
