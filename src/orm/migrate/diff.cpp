#include "orm/migrate/diff.hpp"
#include "orm/migrate/ddl.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <set>

namespace orm::migrate {
namespace {

struct Index {
  std::string table;
  std::vector<std::string> columns;
  bool unique;
  bool operator==(const Index&) const = default;
};
struct Fk {
  std::string table, column, ref_table, ref_column;
  OnDelete on_delete;
  bool operator==(const Fk&) const = default;
};

std::map<std::string, Index> indexes(const Schema& s) {
  std::map<std::string, Index> out;
  auto add = [&](const std::string& table, const std::vector<std::string>& columns, bool unique) {
    std::string name = (unique ? "uq_" : "ix_") + table;
    for(auto& c : columns) name += "_" + c;
    const Index index{table, columns, unique};
    // 列名の "_" のつなぎ方で、別の index が同じ名前になることがある。
    if(const auto [it, added] = out.emplace(name, index); !added && it->second != index) throw Error("index names collide: " + name);
  };
  for(auto& t : s) {
    for(auto& c : t.columns) {
      if(c.unique) add(t.name, {c.name}, true);
      if(c.index) add(t.name, {c.name}, false);
    }
    for(auto& i : t.indexes) add(t.name, i.columns, i.unique);
  }
  return out;
}
std::map<std::string, Fk> foreign_keys(const Schema& s) {
  std::map<std::string, Fk> out;
  for(auto& t : s)
    for(auto& c : t.columns)
      if(!c.ref_table.empty()) out[DdlDialect::fk_name(t.name, c)] = {t.name, c.name, c.ref_table, c.ref_column, c.on_delete};
  return out;
}

// 制約名 -> (テーブル名, 条件式)
std::map<std::string, std::pair<std::string, std::string>> checks(const DdlDialect& g, const Schema& s) {
  std::map<std::string, std::pair<std::string, std::string>> out;
  for(auto& t : s)
    for(auto& c : t.columns)
      if(auto e = g.check_expr(c); !e.empty()) out[DdlDialect::check_name(t.name, c)] = {t.name, e};
  return out;
}

// 主キーの列と、採番するかどうか。
std::set<std::pair<std::string, bool>> primary_key(const Table& t) {
  std::set<std::pair<std::string, bool>> out;
  for(auto& c : t.columns)
    if(c.pk) out.emplace(c.name, c.auto_inc);
  return out;
}

std::string primary_key_list(const DdlDialect& g, const Table& t) {
  std::string out;
  for(auto& c : t.columns)
    if(c.pk) out += (out.empty() ? "" : ", ") + g.q(c.name);
  return out;
}

const Table* find(const Schema& s, std::string_view name) {
  for(auto& t : s)
    if(t.name == name) return &t;
  return nullptr;
}

// 以下の処理は、テーブル名の重複がなく、FK の参照先の列と index の列があることを前提にする。
// 手で直した snapshot などで崩れていると範囲外を読むので、先に拒否する。
void validate(const Schema& s) {
  std::set<std::string> names;
  for(auto& t : s) {
    if(!names.insert(t.name).second) throw Error("duplicate table: " + t.name);
    for(auto& i : t.indexes)
      if(i.columns.empty()) throw Error("index without columns: " + t.name);
    for(auto& c : t.columns)
      if(const Table* ref = find(s, c.ref_table); ref && !c.ref_table.empty() && !ref->find(c.ref_column)) throw Error("unknown referenced column: " + c.ref_table + "." + c.ref_column);
  }
}

// 参照される側を先に並べる。循環参照は、どれか 1 つを先に置いて切る。
std::vector<const Table*> sorted(const std::vector<const Table*>& in) {
  std::vector<const Table*> out;
  std::set<std::string> pending;
  for(auto* t : in) pending.insert(t->name);
  while(out.size() < in.size()) {
    const auto before = out.size();
    for(auto* t : in) {
      if(!pending.contains(t->name)) continue;
      const bool ready = std::ranges::all_of(t->columns, [&](const Column& c) { return c.ref_table == t->name || !pending.contains(c.ref_table); });
      if(ready) out.push_back(t), pending.erase(t->name);
    }
    if(out.size() == before) {
      const Table* first = *std::ranges::find_if(in, [&](const Table* t) { return pending.contains(t->name); });
      out.push_back(first), pending.erase(first->name);
    }
  }
  return out;
}

} // namespace

Plan diff(Schema old, const Schema& target, Dialect d) {
  const DdlDialect& g = ddl_for(d);
  Schema now = target;
  validate(old);
  validate(now);
  for(auto* schema : {&old, &now})
    for(auto& t : *schema)
      for(auto& i : t.indexes)
        for(auto& name : i.columns)
          for(auto& c : t.columns)
            if(c.name == name) c.composite = true;
  Plan plan;
  auto& out = plan.statements;
  const bool sqlite = g.rebuilds(), mysql = d == Dialect::mysql;

  // 名前は rename 前に確定させる (DB 上の index/制約名は rename しても変わらない)。
  auto old_ix = indexes(old);
  auto old_fk = foreign_keys(old);
  const auto old_ck = checks(g, old);
  const auto new_ck = checks(g, now);
  // MySQL は CHECK のある列を rename できないので、変わる CHECK は rename より先に外す。
  // SQLite は ALTER できないので、テーブルを作り直す (下の列の比較で判定する)。
  if(!sqlite)
    for(auto& [name, ck] : old_ck) {
      const auto it = new_ck.find(name);
      if(it != new_ck.end() && it->second == ck) continue;
      // 削除するテーブルは制約ごと消える。
      const bool kept = std::ranges::any_of(now, [&](const Table& t) { return t.name == ck.first || t.renamed_from == ck.first; });
      if(kept) out.push_back("ALTER TABLE " + g.q(ck.first) + " DROP CONSTRAINT " + g.q(name));
    }

  // 新旧の名前がどちらも DB にあるのに旧名を残さない rename を無視すると、旧名の側のデータが削除される。
  const auto conflict = [](const std::string& name, const std::string& from) {
    return Error("rename target already exists: " + name + " (renamed_from " + from + "). Drop it in an earlier migration, or remove a stale renamed_from");
  };
  for(auto& t : now) {
    if(t.renamed_from.empty()) continue;
    if(find(old, t.name)) {
      if(find(old, t.renamed_from) && !find(now, t.renamed_from)) throw conflict(t.name, t.renamed_from);
      continue;
    }
    for(auto& o : old) {
      if(o.name != t.renamed_from) continue;
      out.push_back("ALTER TABLE " + g.q(o.name) + " RENAME TO " + g.q(t.name));
      for(auto& x : old)
        for(auto& c : x.columns)
          if(c.ref_table == o.name) c.ref_table = t.name;
      for(auto& [_, i] : old_ix)
        if(i.table == o.name) i.table = t.name;
      for(auto& [_, f] : old_fk) {
        if(f.table == o.name) f.table = t.name;
        if(f.ref_table == o.name) f.ref_table = t.name;
      }
      o.name = t.name;
    }
  }
  for(auto& t : now) {
    for(auto& o : old) {
      if(o.name != t.name) continue;
      for(auto& c : t.columns) {
        if(c.renamed_from.empty()) continue;
        if(o.find(c.name)) {
          if(o.find(c.renamed_from) && !t.find(c.renamed_from)) throw conflict(t.name + "." + c.name, c.renamed_from);
          continue;
        }
        for(auto& oc : o.columns) {
          if(oc.name != c.renamed_from) continue;
          out.push_back("ALTER TABLE " + g.q(t.name) + " RENAME COLUMN " + g.q(oc.name) + " TO " + g.q(c.name));
          for(auto& x : old)
            for(auto& xc : x.columns)
              if(xc.ref_table == t.name && xc.ref_column == oc.name) xc.ref_column = c.name;
          for(auto& [_, i] : old_ix)
            if(i.table == t.name) std::ranges::replace(i.columns, oc.name, c.name);
          for(auto& [_, f] : old_fk) {
            if(f.table == t.name && f.column == oc.name) f.column = c.name;
            if(f.ref_table == t.name && f.ref_column == oc.name) f.ref_column = c.name;
          }
          oc.name = c.name;
        }
      }
    }
  }

  const auto new_ix = indexes(now);
  const auto new_fk = foreign_keys(now);
  for(auto& [name, i] : new_ix) g.check_name_length(name);
  for(auto& [name, f] : new_fk) g.check_name_length(name);
  for(auto& [name, ck] : new_ck) g.check_name_length(name);
  std::set<std::string> rebuild; // SQLite は列定義や FK を ALTER できないので作り直す

  std::set<std::string> rekeyed; // 主キーが変わる既存のテーブル
  for(auto& t : now) {
    const Table* o = find(old, t.name);
    if(!o || primary_key(*o) == primary_key(t)) continue;
    if(primary_key(t).size() > 1 && std::ranges::any_of(t.columns, &Column::auto_inc)) throw Error("auto_increment cannot be part of a composite primary key");
    rekeyed.insert(t.name);
    plan.destructive.push_back("change primary key of " + t.name);
    if(sqlite) rebuild.insert(t.name);
  }
  // 参照先が unique でなくなる FK は、適用の途中で失敗するので生成しない。
  for(auto& [name, f] : new_fk) {
    if(!rekeyed.contains(f.ref_table)) continue;
    const Table& t = *find(now, f.ref_table);
    const bool sole_key = primary_key(t).size() == 1 && t.find(f.ref_column)->pk;
    const bool unique = std::ranges::any_of(new_ix, [&](auto& kv) { return kv.second.unique && kv.second.table == t.name && kv.second.columns == std::vector{f.ref_column}; });
    if(!sole_key && !unique) throw Error("referenced column is no longer unique: " + f.ref_table + "." + f.ref_column);
  }

  std::vector<std::string> add_cols, alters, drop_cols;
  std::vector<const Table*> created, dropped;
  // 型が変わる列 (テーブル名, 列名)。FK の片側だけは変えられないので、FK を付け直す。
  std::set<std::pair<std::string, std::string>> retyped;
  for(auto& t : now) {
    const Table* o = find(old, t.name);
    if(!o) {
      created.push_back(&t);
      continue;
    }
    const std::string alter = "ALTER TABLE " + g.q(t.name) + " ";
    // MySQL は、キーのない AUTO_INCREMENT の列を残せないので、主キーと列の変更を 1 文にする。
    const bool combine = mysql && rekeyed.contains(t.name);
    std::vector<std::string> clauses;
    if(combine && !primary_key(*o).empty()) clauses.push_back("DROP PRIMARY KEY");
    for(auto& c : t.columns) {
      const Column* oc = o->find(c.name);
      if(!oc) {
        if(!c.nullable && c.def.empty() && !c.auto_inc) throw Error("new NOT NULL column needs default_sql or std::optional: " + t.name + "." + c.name);
        // SQLite は定数でない DEFAULT を持つ列を ADD COLUMN できない。
        const bool computed = c.def.starts_with("(") || std::ranges::starts_with(c.def, std::string_view("CURRENT_"), [](char a, char b) { return std::toupper(static_cast<unsigned char>(a)) == b; });
        if(sqlite && (computed || !c.ref_table.empty() || !g.check_expr(c).empty())) rebuild.insert(t.name);
        if(combine)
          clauses.push_back("ADD COLUMN " + g.column(c, false));
        else
          add_cols.push_back(alter + "ADD COLUMN " + g.column(c, false));
        continue;
      }
      // SQLite の Decimal は 10^scale 倍の整数なので、型や scale を変えると値の意味が変わる。
      if(sqlite && (oc->type == Type::decimal || c.type == Type::decimal) && (oc->type != c.type || oc->scale != c.scale))
        throw Error("changing a Decimal type or scale is not supported on SQLite: " + t.name + "." + c.name);
      const bool type_changed = g.type(*oc) != g.type(c);
      const bool null_changed = oc->nullable != c.nullable, def_changed = oc->def != c.def;
      // oc の名前は rename 済みなので、条件式は中身だけが比べられる。
      const bool check_changed = g.check_expr(*oc) != g.check_expr(c);
      if(check_changed) {
        // 値が増えるだけなら既存の行は必ず通る。
        const bool widened = oc->type == Type::enumeration && std::ranges::all_of(oc->values, [&](auto& v) { return std::ranges::contains(c.values, v); });
        if(!g.check_expr(c).empty() && !widened) plan.destructive.push_back("add or narrow CHECK on " + t.name + "." + c.name);
        if(sqlite) rebuild.insert(t.name);
      }
      // MySQL の AUTO_INCREMENT は列定義の一部。
      const bool auto_changed = mysql && oc->auto_inc != c.auto_inc;
      if(!type_changed && !null_changed && !def_changed && !auto_changed) continue;
      if(type_changed) retyped.emplace(t.name, c.name);
      if(type_changed) plan.destructive.push_back("change type of " + t.name + "." + c.name);
      if(null_changed && !c.nullable) plan.destructive.push_back("set NOT NULL on " + t.name + "." + c.name);
      if(sqlite) {
        rebuild.insert(t.name);
      } else if(combine) {
        clauses.push_back("MODIFY COLUMN " + g.column(c, false));
      } else {
        g.alter_column(t.name, *oc, c, alters);
      }
    }
    for(auto& oc : o->columns) {
      if(t.find(oc.name)) continue;
      plan.destructive.push_back("drop column " + t.name + "." + oc.name);
      if(sqlite && (!oc.ref_table.empty() || !g.check_expr(oc).empty())) rebuild.insert(t.name);
      if(combine)
        clauses.push_back("DROP COLUMN " + g.q(oc.name));
      else
        drop_cols.push_back(alter + "DROP COLUMN " + g.q(oc.name));
    }
    if(!combine) continue;
    if(const auto columns = primary_key_list(g, t); !columns.empty()) clauses.push_back("ADD PRIMARY KEY (" + columns + ")");
    std::string s = alter;
    for(std::size_t i = 0; i < clauses.size(); ++i) s += (i ? ", " : "") + clauses[i];
    alters.push_back(std::move(s));
  }
  for(auto& o : old)
    if(!find(now, o.name)) dropped.push_back(&o), plan.destructive.push_back("drop table " + o.name);

  // SQLite は FK の制約名を使わないので内容だけ比べる。
  auto has_same = [&](const auto& map, const std::string& name, const auto& v) {
    if(sqlite && std::is_same_v<std::decay_t<decltype(v)>, Fk>) return std::ranges::any_of(map, [&](auto& kv) { return kv.second == v; });
    auto it = map.find(name);
    return it != map.end() && it->second == v;
  };
  for(auto& [name, f] : old_fk) {
    if(!find(now, f.table) || has_same(new_fk, name, f)) continue;
    if(sqlite)
      rebuild.insert(f.table);
    else
      out.push_back(g.drop_foreign_key(f.table, name));
  }
  std::vector<std::string> add_fks;
  for(auto& [name, f] : new_fk) {
    if(!find(old, f.table) || has_same(old_fk, name, f)) continue;
    if(sqlite)
      rebuild.insert(f.table);
    else
      add_fks.push_back("ALTER TABLE " + g.q(f.table) + " ADD " + g.fk(f.table, *find(now, f.table)->find(f.column)));
  }
  std::set<std::string> readded;
  // 主キーや FK の列の型を変える間は、関係する FK を外す。内容が変わる FK は上で扱っている。
  if(!sqlite)
    for(auto& [name, f] : old_fk) {
      const bool affected = rekeyed.contains(f.table) || rekeyed.contains(f.ref_table) || retyped.contains({f.table, f.column}) || retyped.contains({f.ref_table, f.ref_column});
      if(!affected) continue;
      const bool kept = find(now, f.table);
      if(kept && !has_same(new_fk, name, f)) continue;
      out.push_back(g.drop_foreign_key(f.table, name));
      readded.insert(name);
      if(kept) add_fks.push_back("ALTER TABLE " + g.q(f.table) + " ADD " + g.fk(f.table, *find(now, f.table)->find(f.column)));
    }
  for(auto& [name, i] : old_ix) {
    if(!find(now, i.table) || rebuild.contains(i.table) || has_same(new_ix, name, i)) continue;
    // FK が使っている index は削除できないので、FK を付け直す。MySQL は FK の列で始まる index、
    // PostgreSQL と MySQL は参照先の unique index が該当する。
    if(!sqlite)
      for(auto& [fk, f] : old_fk) {
        const bool child = g.fk_uses_child_index() && f.table == i.table && f.column == i.columns.front();
        const bool parent = i.unique && i.columns.size() == 1 && f.ref_table == i.table && f.ref_column == i.columns.front();
        // 削除するテーブルの FK も、テーブルの削除は後なので先に外す。
        const bool kept = find(now, f.table);
        if(!(child || parent) || (kept && !has_same(new_fk, fk, f)) || !readded.insert(fk).second) continue;
        out.push_back(g.drop_foreign_key(f.table, fk));
        if(kept) add_fks.push_back("ALTER TABLE " + g.q(f.table) + " ADD " + g.fk(f.table, *find(now, f.table)->find(f.column)));
      }
    out.push_back(g.drop_index(name, i.table));
  }
  // PostgreSQL は、採番と主キーの制約を列の変更の前に外し、後で付ける。
  std::vector<std::string> add_keys;
  for(auto& name : rekeyed) {
    const Table& t = *find(now, name);
    const Table& o = *find(old, name);
    if(!primary_key(o).empty()) g.drop_primary_key(name, out);
    for(auto& c : t.columns) {
      const Column* oc = o.find(c.name);
      if(oc && oc->auto_inc && !c.auto_inc) g.drop_identity(name, c.name, out);
    }
    g.add_primary_key(name, primary_key_list(g, t), add_keys);
    for(auto& c : t.columns) {
      const Column* oc = o.find(c.name);
      if(oc && !oc->auto_inc && c.auto_inc) g.add_identity(name, c.name, add_keys);
    }
  }

  auto keep = [&](std::vector<std::string>& v) {
    for(auto& s : v) {
      const bool rebuilt = std::ranges::any_of(rebuild, [&](auto& t) { return s.starts_with("ALTER TABLE " + g.q(t) + " "); });
      if(!rebuilt) out.push_back(std::move(s));
    }
  };
  // FK の参照先になる unique index は、FK より先に作る。
  auto create_index = [&](const std::string& name, const Index& i) {
    std::string columns;
    for(auto& c : i.columns) columns += (columns.empty() ? "" : ", ") + g.q(c);
    out.push_back(std::string("CREATE ") + (i.unique ? "UNIQUE " : "") + "INDEX " + g.q(name) + " ON " + g.q(i.table) + " (" + columns + ")");
  };
  keep(add_cols);
  keep(alters);
  std::ranges::move(add_keys, std::back_inserter(out));
  for(auto& [name, i] : new_ix)
    if(find(old, i.table) && !rebuild.contains(i.table) && !has_same(old_ix, name, i)) create_index(name, i);
  // まだ作っていないテーブル。循環する FK は、全部作った後で追加する (SQLite は CREATE TABLE に含める)。
  std::set<std::string> later;
  for(auto* t : created) later.insert(t->name);
  std::vector<std::string> cycle_fks;
  for(auto* t : sorted(created)) {
    later.erase(t->name);
    // 自テーブルの unique 列への FK も、index を作った後で追加する。
    Table table = *t;
    std::vector<std::string> self_fks;
    for(auto& c : table.columns) {
      if(sqlite || c.ref_table.empty()) continue;
      const bool self = c.ref_table == table.name && !table.find(c.ref_column)->pk;
      if(!self && !later.contains(c.ref_table)) continue;
      (self ? self_fks : cycle_fks).push_back("ALTER TABLE " + g.q(table.name) + " ADD " + g.fk(table.name, c));
      c.ref_table.clear();
      c.composite = true; // MySQL の列の型を index を付けられるもののままにする
    }
    out.push_back(g.create_table(table, table.name));
    for(auto& [name, i] : new_ix)
      if(i.table == table.name) create_index(name, i);
    std::ranges::move(self_fks, std::back_inserter(out));
  }
  std::ranges::move(cycle_fks, std::back_inserter(out));
  keep(add_fks);
  keep(drop_cols);
  // 列の追加と型変更の後で CHECK を付ける。新規テーブルは CREATE TABLE に含めている。
  if(!sqlite)
    for(auto& [name, ck] : new_ck) {
      const auto it = old_ck.find(name);
      if((it != old_ck.end() && it->second == ck) || !find(old, ck.first)) continue;
      out.push_back("ALTER TABLE " + g.q(ck.first) + " ADD CONSTRAINT " + g.q(name) + " CHECK (" + ck.second + ")");
    }

  for(auto& name : rebuild) {
    const Table& t = *find(now, name);
    const Table& o = *find(old, name);
    const std::string tmp = "_orm_new_" + name;
    std::string cols;
    for(auto& c : t.columns)
      if(o.find(c.name)) cols += (cols.empty() ? "" : ", ") + g.q(c.name);
    out.push_back(g.create_table(t, tmp));
    // SQLite の INTEGER PRIMARY KEY は NULL を採番するので、NULL の行があれば型の不一致で失敗させる。
    std::string source;
    for(auto& c : t.columns) {
      const Column* oc = o.find(c.name);
      if(!oc) continue;
      // 文字列の主キーでは、この置き換えが NULL を実際の値にしてしまう。
      const bool rowid = c.pk && !c.auto_inc && oc->nullable && primary_key(t).size() == 1 && g.type(c) == "INTEGER";
      source += (source.empty() ? "" : ", ") + (rowid ? "coalesce(" + g.q(c.name) + ", 'NULL in primary key')" : g.q(c.name));
    }
    out.push_back("INSERT INTO " + g.q(tmp) + " (" + cols + ") SELECT " + source + " FROM " + g.q(name));
    // AUTOINCREMENT の採番位置を引き継ぐ。引き継がないと削除した行の id が再利用される。
    if(std::ranges::any_of(t.columns, &Column::auto_inc)) {
      const auto literal = [](const std::string& s) {
        std::string r = "'";
        for(char c : s) r += c == '\'' ? "''" : std::string(1, c);
        return r + "'";
      };
      out.push_back("DELETE FROM sqlite_sequence WHERE name = " + literal(tmp) + " AND EXISTS (SELECT 1 FROM sqlite_sequence WHERE name = " + literal(name) + ")");
      out.push_back("INSERT INTO sqlite_sequence (name, seq) SELECT " + literal(tmp) + ", seq FROM sqlite_sequence WHERE name = " + literal(name));
    }
    out.push_back("DROP TABLE " + g.q(name));
    out.push_back("ALTER TABLE " + g.q(tmp) + " RENAME TO " + g.q(name));
  }

  auto drops = sorted(dropped);
  // 循環する FK は、テーブルを削除する前に外す。
  if(!sqlite) {
    std::set<std::string> pending;
    for(auto* t : drops) pending.insert(t->name);
    for(auto* t : drops) {
      pending.erase(t->name);
      for(auto& c : t->columns) {
        const std::string name = DdlDialect::fk_name(t->name, c);
        if(pending.contains(c.ref_table) && !readded.contains(name)) out.push_back(g.drop_foreign_key(t->name, name));
      }
    }
  }
  std::ranges::reverse(drops);
  for(auto* t : drops) out.push_back("DROP TABLE " + g.q(t->name));

  for(auto& [name, i] : new_ix)
    if(rebuild.contains(i.table)) create_index(name, i);
  return plan;
}

Plan down_diff(Schema old, const Schema& now, Dialect d) {
  // 元の名前を now が再利用していると、逆向きの rename ができず、別の列やテーブルを削除してしまう。
  for(auto& t : now) {
    Table* o = nullptr;
    for(auto& x : old)
      if(x.name == t.name) o = &x;
    if(!o && !t.renamed_from.empty()) {
      for(auto& x : old)
        if(x.name == t.renamed_from) o = &x;
      if(o && find(now, t.renamed_from)) throw Error("the old name of a renamed table is reused: " + t.renamed_from);
      if(o) o->renamed_from = t.name;
    }
    if(!o) continue;
    for(auto& c : t.columns) {
      if(c.renamed_from.empty() || o->find(c.name)) continue;
      for(auto& oc : o->columns) {
        if(oc.name != c.renamed_from) continue;
        if(t.find(oc.name)) throw Error("the old name of a renamed column is reused: " + t.name + "." + oc.name);
        oc.renamed_from = c.name;
      }
    }
  }
  return diff(now, old, d);
}

} // namespace orm::migrate
