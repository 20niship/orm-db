#include "orm/migrate/runner.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <map>
#include <set>

#include "orm/introspect/codegen.hpp"
#include "orm/migrate/diff.hpp"
#include "orm/migrate/snapshot.hpp"

namespace orm::migrate {
namespace {

constexpr std::string_view breakpoint = "\n--> statement-breakpoint\n";
constexpr std::string_view destructive_mark = "\n-- destructive: ";
constexpr std::string_view irreversible_mark = "\n-- irreversible: ";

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
  for(unsigned char c : s) h = (h ^ c) * 1099511628211ull;
  return std::format("{:016x}", h);
}
const char* dialect_name(Dialect d) {
  return d == Dialect::sqlite ? "sqlite" : d == Dialect::postgres ? "postgres" : "mysql";
}
std::string header(Dialect d) {
  return std::string("-- dialect: ") + dialect_name(d);
}
// コメント行にする。名前に改行が含まれても SQL の区切りにならないようにする。
std::string comment(std::string_view mark, std::string text) {
  std::ranges::replace(text, '\n', ' ');
  return std::string(mark) + text;
}

std::string read_script(const std::filesystem::path& p, Dialect d) {
  std::string sql = read(p);
  std::erase(sql, '\r'); // 改行が CRLF に変換された checkout でも同じに扱う (checksum も CR を含まない)。
  if(!sql.starts_with(header(d) + "\n")) throw Error(p.parent_path().filename().string() + " was generated for another database");
  // 最初の区切りより前は実行しない。そこに文があると、何もせずに履歴だけが進む。
  std::string_view head = std::string_view(sql).substr(0, sql.find(breakpoint));
  while(!head.empty()) {
    const auto line = head.substr(0, head.find('\n'));
    head.remove_prefix(std::min(line.size() + 1, head.size()));
    const auto text = line.substr(std::min(line.find_first_not_of(" \t"), line.size()));
    if(!text.empty() && !text.starts_with("--")) throw Error(p.parent_path().filename().string() + "/" + p.filename().string() + ": write SQL after a --> statement-breakpoint line");
  }
  return sql;
}
// 区切りより後ろの文を順に実行する。
void run_script(Db& db, std::string_view sql) {
  while(true) {
    const auto pos = sql.find(breakpoint);
    if(pos == sql.npos) break;
    sql.remove_prefix(pos + breakpoint.size());
    db.run(sql.substr(0, sql.find(breakpoint)));
  }
}

using History = std::map<std::string, std::pair<std::string, bool>>; // name -> (checksum, applied)

History history(Db& db) {
  History out;
  for(auto& r : db.run("SELECT name, checksum, applied FROM _orm_migrations").rows) out[std::get<std::string>(r[0])] = {std::get<std::string>(r[1]), std::get<std::int64_t>(r[2]) != 0};
  return out;
}
// 手元のファイルと履歴が食い違う場合は、何も実行しない。
History checked_history(Db& db, const std::vector<std::filesystem::path>& local) {
  std::set<std::string> names;
  for(auto& p : local) names.insert(p.filename().string());
  History h = history(db);
  for(auto& [name, rec] : h) {
    if(!names.contains(name)) throw Error("applied migration is missing locally: " + name);
    if(!rec.second) throw Error("migration failed halfway, fix the database by hand: " + name);
  }
  return h;
}

// apply と rollback の間だけ、他の実行を止めて session の設定を変える。
class Session {
public:
  explicit Session(Db& db) : db_(db), d_(db.dialect()) {
    // transaction 内では SQLite の PRAGMA foreign_keys = OFF が無視され、テーブル作り直しで子行が消える。
    if(db.in_transaction()) throw Error("migrations cannot run inside a transaction");
    if(d_ == Dialect::postgres) db.run("SELECT pg_advisory_lock(727274)");
    if(d_ == Dialect::mysql && db.run("SELECT GET_LOCK(CONCAT('orm_migrate:', DATABASE()), 30)").rows.at(0).at(0) != Value(std::int64_t{1})) throw Error("could not get migration lock");
    try {
      // lock の後で作る (PostgreSQL は CREATE TABLE IF NOT EXISTS を同時に実行すると失敗しうる)。
      detail::ensure_history(db);
      // AUTO_INCREMENT を付ける変更で、MySQL が既存の 0 を振り直さないようにする。
      if(d_ == Dialect::mysql) {
        sql_mode_ = db.run("SELECT @@SESSION.sql_mode").rows.at(0).at(0);
        db.run("SET SESSION sql_mode = CONCAT(@@SESSION.sql_mode, ',NO_AUTO_VALUE_ON_ZERO')");
      }
      // SQLite のテーブル作り直しは FK を切らないと ON DELETE CASCADE で子が消える。
      if(d_ == Dialect::sqlite) db.run("PRAGMA foreign_keys = OFF");
    } catch(...) {
      release();
      throw;
    }
  }
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  ~Session() { release(); }

private:
  void release() noexcept {
    try {
      if(d_ == Dialect::sqlite) db_.run("PRAGMA foreign_keys = ON");
      if(d_ == Dialect::postgres) db_.run("SELECT pg_advisory_unlock(727274)");
      if(d_ == Dialect::mysql && !std::holds_alternative<std::monostate>(sql_mode_)) db_.run("SET SESSION sql_mode = ?", std::span(&sql_mode_, 1));
      if(d_ == Dialect::mysql) db_.run("SELECT RELEASE_LOCK(CONCAT('orm_migrate:', DATABASE()))");
    } catch(const Error&) { // 接続が切れればロックも解放される
    }
  }
  Db& db_;
  Dialect d_;
  Value sql_mode_;
};

void check_foreign_keys(Db& db, const std::string& name) {
  if(db.dialect() == Dialect::sqlite && !db.run("PRAGMA foreign_key_check").rows.empty()) throw Error("foreign key violation after " + name);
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
  const Plan plan = diff(old, now, d);
  if(plan.statements.empty()) return std::nullopt;
  if(!allow_destructive && !plan.destructive.empty()) {
    std::string msg = "destructive changes (use --allow-destructive, or renamed_from for renames):";
    for(auto& s : plan.destructive) msg += "\n  " + s;
    throw Error(msg);
  }

  std::string down = header(d);
  try {
    const Plan reverse = down_diff(old, now, d);
    for(auto& s : reverse.destructive) down += comment(destructive_mark, s);
    for(auto& s : reverse.statements) down += std::string(breakpoint) + s;
  } catch(const Error& e) { // 戻せない変更でも up は作る。rollback はこの理由を出して止まる。
    down = header(d) + comment(irreversible_mark, e.what());
  }

  int number = 1;
  if(!existing.empty()) number = std::stoi(existing.back().filename().string()) + 1;
  const auto out = dir / std::format("{:04}_{}", number, name);
  std::filesystem::create_directories(out);
  std::string sql = header(d);
  for(auto& s : plan.statements) sql += std::string(breakpoint) + s;
  write(out / "up.sql", sql + "\n");
  write(out / "down.sql", down + "\n");
  write(out / "schema.snapshot", serialize(now));
  return out;
}

std::vector<std::string> apply(Db& db, const std::filesystem::path& dir) {
  const Session session(db);
  const Dialect d = db.dialect();
  const auto local = detail::list(dir);
  const History applied = checked_history(db, local);
  // 適用済みより前の名前の migration は、snapshot の差分が前提と合わないので適用しない。
  if(!applied.empty())
    for(auto& path : local)
      if(const std::string name = path.filename().string(); !applied.contains(name) && name < applied.rbegin()->first)
        throw Error("pending migration is older than an applied one, regenerate it: " + name);

  std::vector<std::string> done;
  for(auto& path : local) {
    const std::string name = path.filename().string();
    const std::string sql = read_script(path / "up.sql", d);
    const std::string sum = checksum(sql);
    auto check = [&] { // 適用済みなら true
      const auto h = history(db);
      const auto it = h.find(name);
      if(it == h.end()) return false;
      if(it->second.first != sum) throw Error("applied migration was modified: " + name);
      return true;
    };
    auto record = [&](int state) {
      const std::vector<Value> p{name, sum, std::int64_t{state}};
      db.run("INSERT INTO _orm_migrations (name, checksum, applied) VALUES (?, ?, ?)", p);
    };

    if(d == Dialect::mysql) {
      if(check()) continue;
      record(0);
      run_script(db, sql);
      const std::vector<Value> p{name};
      db.run("UPDATE _orm_migrations SET applied = 1 WHERE name = ?", p);
      done.push_back(name);
      continue;
    }
    bool ran = false;
    db.transaction([&] {
      if(check()) return;
      run_script(db, sql);
      check_foreign_keys(db, name);
      record(1);
      ran = true;
    });
    if(ran) done.push_back(name);
  }
  return done;
}

std::optional<std::string> rollback(Db& db, const std::filesystem::path& dir, bool allow_data_loss) {
  const Session session(db);
  const Dialect d = db.dialect();
  const auto local = detail::list(dir);
  std::optional<std::string> done;
  const auto revert = [&] {
    const History applied = checked_history(db, local);
    if(applied.empty()) return;
    const auto& [name, rec] = *applied.rbegin();
    if(checksum(read_script(dir / name / "up.sql", d)) != rec.first) throw Error("applied migration was modified: " + name);
    if(!std::filesystem::exists(dir / name / "down.sql")) throw Error("down.sql not found: " + name);
    const std::string sql = read_script(dir / name / "down.sql", d);
    const std::string_view head = std::string_view(sql).substr(0, sql.find(breakpoint));
    if(const auto p = head.find(irreversible_mark); p != head.npos) throw Error("cannot roll back " + name + ": " + std::string(head.substr(p + irreversible_mark.size())));
    if(!allow_data_loss && head.contains(destructive_mark)) {
      std::string msg = "rolling back " + name + " can lose data (use --allow-data-loss):";
      for(auto p = head.find(destructive_mark); p != head.npos; p = head.find(destructive_mark, p + 1)) {
        const auto rest = head.substr(p + destructive_mark.size());
        msg += "\n  " + std::string(rest.substr(0, rest.find('\n')));
      }
      throw Error(msg);
    }
    const std::vector<Value> p{name};
    // MySQL の DDL は rollback できないので、途中で失敗したら applied = 0 のまま残す。
    if(d == Dialect::mysql) db.run("UPDATE _orm_migrations SET applied = 0 WHERE name = ?", p);
    run_script(db, sql);
    check_foreign_keys(db, name);
    db.run("DELETE FROM _orm_migrations WHERE name = ?", p);
    done = name;
  };
  if(d == Dialect::mysql)
    revert();
  else
    db.transaction(revert);
  return done;
}

std::string baseline(Db& db, const std::filesystem::path& dir, bool allow_drift) {
  if(db.in_transaction()) throw Error("migrations cannot run inside a transaction");
  const auto local = detail::list(dir);
  if(local.empty()) throw Error("baseline needs a migration: generate one from the pulled models first");
  const std::string name = local.front().filename().string();
  const std::string sum = checksum(read_script(local.front() / "up.sql", db.dialect()));
  const auto require_empty = [&] {
    if(!history(db).empty()) throw Error("baseline needs an empty migration history");
  };
  // 失敗する場合は、履歴テーブルも作らない。
  const auto report = introspect::read(db);
  if(report.has_history) require_empty();
  if(!allow_drift) {
    auto differences = introspect::compare(parse(read(local.front() / "schema.snapshot")), report.schema, db.dialect());
    // SQLite はテーブルを作り直して変更するので、読めない項目は後の migration で黙って消える。
    if(db.dialect() == Dialect::sqlite)
      for(auto& s : report.lost) differences.push_back("a table rebuild would drop it: " + s);
    if(!differences.empty()) {
      std::string msg = "the database differs from " + name + " (use --allow-drift to mark it applied anyway):";
      for(auto& s : differences) msg += "\n  " + s;
      throw Error(msg);
    }
  }
  const Session session(db);
  db.transaction([&] {
    require_empty();
    const std::vector<Value> p{name, sum, std::int64_t{1}};
    db.run("INSERT INTO _orm_migrations (name, checksum, applied) VALUES (?, ?, ?)", p);
  });
  return name;
}

Drift drift(Db& db, const std::filesystem::path& dir) {
  auto report = introspect::read(db);
  const History applied = report.has_history ? checked_history(db, detail::list(dir)) : History{};
  if(applied.empty()) throw Error("no applied migration to compare with (run apply or baseline)");
  const Schema expected = parse(read(dir / applied.rbegin()->first / "schema.snapshot"));
  return {introspect::compare(expected, report.schema, db.dialect()), std::move(report.warnings)};
}

} // namespace orm::migrate
