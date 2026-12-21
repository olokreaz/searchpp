#include "semgraph/query.hpp"
#include <algorithm>
#include <limits>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
namespace semgraph {
namespace {
Symbol readSymbol(Statement &s) {
  return {s.str(0),
          s.str(1),
          s.str(2),
          s.str(3),
          {s.str(4), int(s.integer(5)), int(s.integer(6))},
          bool(s.integer(7))};
}
Edge readEdge(Statement &s) {
  return {s.str(0), s.str(1), s.str(2), {s.str(3), int(s.integer(4)), int(s.integer(5))},
          s.str(6), s.str(7), s.str(8), bool(s.integer(9))};
}
} // namespace
std::vector<Symbol> Query::search(const SymbolFilter &f) const {
  auto chars = std::count_if(f.text.begin(), f.text.end(),
                             [](unsigned char c) { return (c & 0xc0) != 0x80; });
  bool trigram = chars >= 3;
  std::string sql = "SELECT * FROM symbol_catalog WHERE ";
  sql += trigram ? "rowid IN (SELECT rowid FROM symbol_search WHERE "
                   "symbol_search MATCH ?)"
                 : "instr(lower(name),lower(?))>0";
  sql += " AND (?='' OR kind=?) AND instr(file,?)>0 AND instr(type,?)>0 "
         "AND (?='' OR EXISTS (SELECT 1 FROM graph_edges g JOIN symbol_catalog parent ON "
         "parent.id=g.src "
         "WHERE g.dst=symbol_catalog.id AND g.kind='Contains' AND instr(parent.name,?)>0)) "
         "ORDER BY name,id LIMIT ?";
  Statement s(storage_.db(), sql);
  std::string pattern;
  if (trigram) {
    pattern = '"';
    for (char c : f.text) {
      if (c == '"')
        pattern += '"';
      pattern += c;
    }
    pattern += '"';
  } else
    pattern = f.text;
  s.bind(1, pattern);
  s.bind(2, f.kind);
  s.bind(3, f.kind);
  s.bind(4, f.file);
  s.bind(5, f.type);
  s.bind(6, f.scope);
  s.bind(7, f.scope);
  s.bind(8, f.limit ? static_cast<long long>(f.limit) : -1LL);
  std::vector<Symbol> out;
  while (s.step())
    out.push_back(readSymbol(s));
  return out;
}
std::optional<Symbol> Query::symbol(const std::string &id) const {
  Statement s(storage_.db(), "SELECT * FROM symbol_catalog WHERE id=?");
  s.bind(1, id);
  if (s.step())
    return readSymbol(s);
  return {};
}
std::vector<Edge> Query::rawEdges(const std::string &id, Direction dir, const EdgeFilter &f) const {
  std::string sql = "SELECT * FROM graph_relations WHERE ";
  sql += dir == Direction::Outgoing ? "src=?" : "dst=?";
  sql += " AND (?='' OR kind=?) AND (?='' OR instr(args,?)>0) AND (?<0 OR "
         "potential=?) AND instr(file,?)>0";
  auto arguments = f.argumentMatches;
  if (f.argumentMatch)
    arguments.push_back(*f.argumentMatch);
  for (size_t i = 0; i < arguments.size(); ++i)
    sql += " AND json_extract(CASE WHEN json_valid(args) THEN args ELSE 'null' "
           "END,?)=?";
  sql += " ORDER BY kind,file,line,col LIMIT ?";
  Statement s(storage_.db(), sql);
  s.bind(1, id);
  s.bind(2, f.kind);
  s.bind(3, f.kind);
  s.bind(4, f.argument);
  s.bind(5, f.argument);
  int potential = f.potential ? int(*f.potential) : -1;
  s.bind(6, potential);
  s.bind(7, potential);
  s.bind(8, f.file);
  int next = 9;
  for (const auto &a : arguments) {
    using Field = EdgeFilter::Argument::Field;
    auto field = a.field == Field::Constant ? "value" : a.field == Field::Text ? "text" : "type";
    s.bind(next++, "$[" + std::to_string(a.index) + "]." + field);
    s.bind(next++, a.value);
  }
  s.bind(next, f.limit ? static_cast<long long>(f.limit) : -1LL);
  std::vector<Edge> out;
  while (s.step())
    out.push_back(readEdge(s));
  return out;
}
std::vector<Edge> Query::edges(const std::string &id, Direction dir, const EdgeFilter &f) const {
  if (f.kind != "Calls" || !f.expandVirtual || (f.potential && !*f.potential))
    return rawEdges(id, dir, f);
  auto unbounded = f;
  unbounded.limit = 0;
  std::vector<Edge> result;
  readSnapshot([&] {
    result = rawEdges(id, dir, unbounded);
    auto overrides = EdgeFilter::forRelation(RelationKind::Overrides);
    constexpr auto unlimitedDepth = std::numeric_limits<size_t>::max();
    if (dir == Direction::Outgoing) {
      size_t original = result.size();
      for (size_t i = 0; i < original; ++i) {
        auto call = result[i];
        if (!call.potential)
          continue;
        for (auto &candidate : walk(call.to, Direction::Incoming, unlimitedDepth, overrides)) {
          if (candidate.depth == 0)
            continue;
          auto edge = call;
          edge.to = candidate.id;
          result.push_back(std::move(edge));
        }
      }
    } else {
      unbounded.potential = true;
      for (auto &base : walk(id, Direction::Outgoing, unlimitedDepth, overrides)) {
        if (base.depth == 0)
          continue;
        for (auto &edge : rawEdges(base.id, Direction::Incoming, unbounded)) {
          edge.to = id;
          result.push_back(std::move(edge));
        }
      }
    }
  });
  auto key = [](const Edge &edge) {
    return std::tie(edge.position.file, edge.position.line, edge.position.column, edge.from,
                    edge.to, edge.context, edge.type, edge.arguments, edge.potential);
  };
  std::sort(result.begin(), result.end(),
            [&](const Edge &a, const Edge &b) { return key(a) < key(b); });
  result.erase(std::unique(result.begin(), result.end(),
                           [&](const Edge &a, const Edge &b) { return key(a) == key(b); }),
               result.end());
  if (f.limit && result.size() > f.limit)
    result.resize(f.limit);
  return result;
}
std::vector<Visit> Query::walk(const std::string &start, Direction dir, size_t depth,
                               const EdgeFilter &f) const {
  std::vector<Visit> out;
  readSnapshot([&] {
    if (!symbol(start))
      return;
    out.push_back({start, 0});
    std::unordered_set<std::string> seen{start};
    for (size_t i = 0; i < out.size(); ++i) {
      auto node = out[i];
      if (node.depth >= depth)
        continue;
      for (auto &edge : edges(node.id, dir, f)) {
        auto id = dir == Direction::Outgoing ? edge.to : edge.from;
        if (seen.insert(id).second)
          out.push_back({id, node.depth + 1});
      }
    }
  });
  return out;
}
std::vector<std::string> Query::path(const std::string &start, const std::string &goal,
                                     size_t depth, const EdgeFilter &f) const {
  std::vector<std::string> result;
  readSnapshot([&] {
    if (!symbol(start) || !symbol(goal))
      return;
    std::vector<Visit> queue{{start, 0}};
    std::unordered_map<std::string, std::string> previous{{start, ""}};
    for (size_t i = 0; i < queue.size(); ++i) {
      auto node = queue[i];
      if (node.id == goal) {
        for (auto id = goal; !id.empty(); id = previous.at(id))
          result.push_back(id);
        std::reverse(result.begin(), result.end());
        return;
      }
      if (node.depth >= depth)
        continue;
      for (auto &edge : edges(node.id, Direction::Outgoing, f))
        if (previous.emplace(edge.to, node.id).second)
          queue.push_back({edge.to, node.depth + 1});
    }
  });
  return result;
}
std::vector<Symbol> Query::allSymbols() const {
  std::vector<Symbol> out;
  visitSymbols([&](const Symbol &symbol) { out.push_back(symbol); });
  return out;
}
std::vector<Edge> Query::allEdges() const {
  std::vector<Edge> out;
  visitEdges([&](const Edge &edge) { out.push_back(edge); });
  return out;
}
void Query::visitSymbols(const std::function<void(const Symbol &)> &visitor) const {
  Statement s(storage_.db(), "SELECT * FROM symbol_catalog ORDER BY id");
  while (s.step())
    visitor(readSymbol(s));
}
void Query::visitEdges(const std::function<void(const Edge &)> &visitor) const {
  Statement s(storage_.db(), "SELECT * FROM graph_relations ORDER BY src,dst,kind,file,line,col");
  while (s.step())
    visitor(readEdge(s));
}
void Query::readSnapshot(const std::function<void()> &work) const {
  auto db = storage_.db();
  if (!sqlite3_get_autocommit(db)) {
    work();
    return;
  }
  Statement(db, "BEGIN").step();
  try {
    work();
    Statement(db, "COMMIT").step();
  } catch (...) {
    if (!sqlite3_get_autocommit(db))
      Statement(db, "ROLLBACK").step();
    throw;
  }
}
} // namespace semgraph
