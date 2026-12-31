#include "orm/migrate/cli.hpp"

#include <fstream>
#include <iostream>
#include <set>

#include "orm/introspect/codegen.hpp"
#include "orm/migrate/runner.hpp"

namespace orm::migrate::detail {

int run_cli(int argc, char** argv, const Schema& schema, Dialect d, const std::function<std::unique_ptr<Driver>()>& connect, const CliOptions& options) try {
  const std::filesystem::path& dir = options.dir;
  const std::string_view cmd = argc > 1 ? argv[1] : "";
  if(cmd == "generate" && argc > 2) {
    const bool force = argc > 3 && std::string_view(argv[3]) == "--allow-destructive";
    auto p = generate(dir, argv[2], schema, d, force);
    std::cout << (p ? "created " + p->string() : "no changes") << '\n';
  } else if(cmd == "apply") {
    Db db(connect());
    for(auto& n : apply(db, dir)) std::cout << "applied " << n << '\n';
  } else if(cmd == "rollback" && (argc == 2 || (argc == 3 && std::string_view(argv[2]) == "--allow-data-loss"))) {
    Db db(connect());
    const auto name = rollback(db, dir, argc == 3);
    std::cout << (name ? "rolled back " + *name : "nothing to roll back") << '\n';
  } else if(cmd == "status") {
    Db db(connect());
    ensure_history(db);
    std::set<std::string> applied;
    for(auto& r : db.run("SELECT name FROM _orm_migrations WHERE applied = 1").rows) applied.insert(std::get<std::string>(r[0]));
    for(auto& p : list(dir)) std::cout << (applied.contains(p.filename().string()) ? "applied  " : "pending  ") << p.filename().string() << '\n';
  } else if(cmd == "pull" && argc == 3) {
    const auto out = std::filesystem::path(argv[2]) / "models.hpp";
    // 手で直したファイルを上書きしない。
    if(std::filesystem::exists(out)) throw Error(out.string() + " already exists");
    Db db(connect());
    auto report = introspect::read(db);
    const std::string text = introspect::header(report.schema, db.dialect(), report.warnings);
    std::filesystem::create_directories(argv[2]);
    // noreplace は、この間に作られたファイルや、リンク先がない symlink への書き込みも拒否する。
    std::ofstream file(out, std::ios::binary | std::ios::noreplace);
    file << text;
    if(!file.flush()) throw Error("cannot write " + out.string());
    for(auto& w : report.warnings) std::cerr << "warning: " << w << '\n';
    std::cout << "created " << out.string() << '\n';
  } else if(cmd == "baseline" && (argc == 2 || (argc == 3 && std::string_view(argv[2]) == "--allow-drift"))) {
    Db db(connect());
    std::cout << "marked as applied: " << baseline(db, dir, argc == 3) << '\n';
  } else if(cmd == "drift" && argc == 2) {
    Db db(connect());
    const auto result = drift(db, dir);
    for(auto& w : result.warnings) std::cerr << "warning: " << w << '\n';
    for(auto& s : result.differences) std::cout << s << '\n';
    if(!result.differences.empty()) return 1;
    std::cout << "no drift\n";
  } else if(cmd == "seed" && argc == 2) {
    if(!options.seed) throw Error("no seed function: pass {.seed = ...} to cli()");
    Db db(connect());
    db.transaction([&] { options.seed(db); });
    std::cout << "seeded\n";
  } else {
    std::cerr << "usage: generate <name> [--allow-destructive] | apply | rollback [--allow-data-loss] | status | pull <dir> | baseline [--allow-drift] | drift | seed\n";
    return 2;
  }
  return 0;
} catch(const std::exception& e) {
  std::cerr << "error: " << e.what() << '\n';
  return 1;
}

} // namespace orm::migrate::detail
