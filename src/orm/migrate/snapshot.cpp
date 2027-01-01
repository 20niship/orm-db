#include "orm/migrate/snapshot.hpp"

#include <iomanip>
#include <sstream>

namespace orm::migrate {

std::string serialize(const Schema& s) {
  std::ostringstream o;
  o << "V " << snapshot_version << '\n';
  for(auto& t : s) {
    o << "T " << std::quoted(t.name) << '\n';
    for(auto& c : t.columns) {
      o << "C " << std::quoted(c.name) << ' ' << int(c.type) << ' ' << c.nullable << ' ' << c.pk << ' ' << c.auto_inc << ' ' << c.unique << ' ' << c.index << ' ' << c.max_len << ' '
        << std::quoted(c.def) << ' ' << std::quoted(c.ref_table) << ' ' << std::quoted(c.ref_column) << ' ' << int(c.on_delete) << ' ' << c.precision << ' ' << c.scale << ' ' << c.values.size();
      for(auto& v : c.values) o << ' ' << std::quoted(v);
      o << '\n';
    }
    for(auto& i : t.indexes) {
      o << "I " << i.unique << ' ' << i.columns.size();
      for(auto& c : i.columns) o << ' ' << std::quoted(c);
      o << '\n';
    }
  }
  return o.str();
}
Schema parse(const std::string& text) {
  std::istringstream in(text);
  Schema s;
  std::string tag;
  int version = 1;
  if((in >> std::ws).peek() == 'V') {
    if(!(in >> tag >> version) || tag != "V" || version < 1) throw Error("broken snapshot");
    if(version > snapshot_version) throw Error("snapshot was written by a newer version of orm");
  }
  while(in >> tag) {
    if(tag == "T") {
      s.emplace_back();
      in >> std::quoted(s.back().name);
    } else if(tag == "C" && !s.empty()) {
      Column c;
      int type = 0, on_delete = 0;
      in >> std::quoted(c.name) >> type >> c.nullable >> c.pk >> c.auto_inc >> c.unique >> c.index >> c.max_len >> std::quoted(c.def) >> std::quoted(c.ref_table) >> std::quoted(c.ref_column) >>
        on_delete;
      if(version >= 2) {
        std::size_t n = 0;
        in >> c.precision >> c.scale >> n;
        for(std::string v; n && in >> std::quoted(v); --n) c.values.push_back(v);
      }
      // 範囲外の値は、後の分岐がどれにも当たらず誤った SQL になる。
      if(type < 0 || type > int(Type::json) || on_delete < 0 || on_delete > int(OnDelete::restrict_)) throw Error("broken snapshot");
      c.type = Type(type);
      c.on_delete = OnDelete(on_delete);
      s.back().columns.push_back(std::move(c));
    } else if(tag == "I" && version >= 2 && !s.empty()) {
      IndexDef i;
      std::size_t n = 0;
      in >> i.unique >> n;
      for(std::string c; n && in >> std::quoted(c); --n) i.columns.push_back(c);
      s.back().indexes.push_back(std::move(i));
    } else {
      throw Error("broken snapshot");
    }
    if(!in) throw Error("broken snapshot");
  }
  return s;
}

} // namespace orm::migrate
