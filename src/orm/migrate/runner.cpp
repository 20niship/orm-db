#include "orm/migrate/runner.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <map>
#include <set>

#include "orm/migrate/diff.hpp"
#include "orm/migrate/snapshot.hpp"

namespace orm::migrate {
namespace {

constexpr std::string_view breakpoint = "\n--> statement-breakpoint\n";

std::string read(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  if(!in) throw Error("cannot read " + p.string());
  return {std::istreambuf_iterator<char>(in), {}};
}
void write(const std::filesystem::path& p, std::string_view text) {
  std::ofstream out(p, std::ios::binary);
  out << text;
  if(!out.flush()) throw Error("cannot write " + p.string());
}
// 適用済みファイルの書き換え検知用 (改ざん対策ではない)。
std::string checksum(std::string_view s) {
  std::uint64_t h = 1469598103934665603ull;
  for(unsigned char c : s)
    if(c != '\r') h = (h ^ c) * 1099511628211ull;
  return std::format("{:016x}", h);
}
const char* dialect_name(Dialect d) {
  return d == Dialect::sqlite ? "sqlite" : d == Dialect::postgres ? "postgres" : "mysql";
}

} // namespace

namespace detail {

std::vector<std::filesystem::path> list(const std::filesystem::path& dir) {
  std::vector<std::filesystem::path> out;
  if(std::filesystem::exists(dir))
    for(auto& e : std::filesystem::directory_iterator(dir))
      if(e.is_directory()) out.push_back(e.path());
  std::ranges::sort(out);
  return out;
}

void ensure_history(Db& db) {
  db.run("CREATE TABLE IF NOT EXISTS _orm_migrations (name VARCHAR(255) PRIMARY KEY, "
         "checksum VARCHAR(16) NOT NULL, applied INTEGER NOT NULL)");
}

} // namespace detail

std::optional<std::filesystem::path> generate(const std::filesystem::path& dir, std::string_view name, const Schema& now, Dialect d, bool allow_destructive) {
  const bool valid = !name.empty() && std::ranges::all_of(name, [](unsigned char c) { return std::isalnum(c) || c == '_'; });
  if(!valid) throw Error("migration name must match [A-Za-z0-9_]+");
  const auto existing = detail::list(dir);
  Schema old;
  if(!existing.empty()) old = parse(read(existing.back() / "schema.snapshot"));
  const Plan plan = diff(std::move(old), now, d);
  if(plan.statements.empty()) return std::nullopt;
  if(!allow_destructive && !plan.destructive.empty()) {
    std::string msg = "destructive changes (use --allow-destructive, or renamed_from for renames):";
    for(auto& s : plan.destructive) msg += "\n  " + s;
    throw Error(msg);
  }
  int number = 1;
  if(!existing.empty()) number = std::stoi(existing.back().filename().string()) + 1;
  const auto out = dir / std::format("{:04}_{}", number, name);
  std::filesystem::create_directories(out);
  std::string sql = std::format("-- dialect: {}", dialect_name(d));
  for(auto& s : plan.statements) sql += std::string(breakpoint) + s;
  write(out / "up.sql", sql + "\n");
  write(out / "schema.snapshot", serialize(now));
  return out;
}

std::vector<std::string> apply(Db& db, const std::filesystem::path& dir) {
  // transaction 内では SQLite の PRAGMA foreign_keys = OFF が無視され、テーブル作り直しで子行が消える。
  if(db.in_transaction()) throw Error("apply() cannot be called inside a transaction");
  const Dialect d = db.dialect();
  detail::ensure_history(db);

  struct Lock {
    Db& db;
    Dialect d;
    Lock(Db& db, Dialect d) : db(db), d(d) {
      if(d == Dialect::postgres) db.run("SELECT pg_advisory_lock(727274)");
      if(d == Dialect::mysql && db.run("SELECT GET_LOCK(CONCAT('orm_migrate:', DATABASE()), 30)").rows.at(0).at(0) != Value(std::int64_t{1})) throw Error("could not get migration lock");
    }
    ~Lock() {
      try {
        if(d == Dialect::postgres) db.run("SELECT pg_advisory_unlock(727274)");
        if(d == Dialect::mysql) db.run("SELECT RELEASE_LOCK(CONCAT('orm_migrate:', DATABASE()))");
      } catch(const Error&) { // 接続が切れればロックも解放される
      }
    }
  } lock(db, d);

  auto history = [&] {
    std::map<std::string, std::pair<std::string, bool>> out;
    for(auto& r : db.run("SELECT name, checksum, applied FROM _orm_migrations").rows) out[std::get<std::string>(r[0])] = {std::get<std::string>(r[1]), std::get<std::int64_t>(r[2]) != 0};
    return out;
  };

  const auto local = detail::list(dir);
  std::set<std::string> names;
  for(auto& p : local) names.insert(p.filename().string());
  for(auto& [name, rec] : history()) {
    if(!names.contains(name)) throw Error("applied migration is missing locally: " + name);
    if(!rec.second) throw Error("migration failed halfway, fix the database by hand: " + name);
  }

  std::vector<std::string> done;
  for(auto& path : local) {
    const std::string name = path.filename().string();
    std::string sql = read(path / "up.sql");
    std::erase(sql, '\r'); // 改行が CRLF に変換された checkout でも同じに扱う (checksum も CR を無視する)。
    const std::string sum = checksum(sql);
    const std::string header = std::string("-- dialect: ") + dialect_name(d);
    if(!sql.starts_with(header + "\n")) throw Error(name + " was generated for another database");

    auto run_all = [&] {
      std::string_view rest = sql;
      while(true) {
        const auto pos = rest.find(breakpoint);
        if(pos == rest.npos) break;
        rest.remove_prefix(pos + breakpoint.size());
        db.run(rest.substr(0, rest.find(breakpoint)));
      }
    };
    auto check = [&] { // 適用済みなら true
      auto h = history();
      auto it = h.find(name);
      if(it == h.end()) return false;
      if(it->second.first != sum) throw Error("applied migration was modified: " + name);
      return true;
    };
    auto record = [&](int applied) {
      const std::vector<Value> p{name, sum, std::int64_t{applied}};
      db.run("INSERT INTO _orm_migrations (name, checksum, applied) VALUES (?, ?, ?)", p);
    };

    if(d == Dialect::mysql) {
      if(check()) continue;
      record(0);
      run_all();
      const std::vector<Value> p{name};
      db.run("UPDATE _orm_migrations SET applied = 1 WHERE name = ?", p);
      done.push_back(name);
      continue;
    }
    // SQLite のテーブル作り直しは FK を切らないと ON DELETE CASCADE で子が消える。
    if(d == Dialect::sqlite) db.run("PRAGMA foreign_keys = OFF");
    try {
      bool ran = false;
      db.transaction([&] {
        if(check()) return;
        run_all();
        if(d == Dialect::sqlite && !db.run("PRAGMA foreign_key_check").rows.empty()) throw Error("foreign key violation after " + name);
        record(1);
        ran = true;
      });
      if(ran) done.push_back(name);
    } catch(...) {
      if(d == Dialect::sqlite) db.run("PRAGMA foreign_keys = ON");
      throw;
    }
    if(d == Dialect::sqlite) db.run("PRAGMA foreign_keys = ON");
  }
  return done;
}

} // namespace orm::migrate
