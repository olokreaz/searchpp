#include "semgraph/query.hpp"
#include "semgraph/filter.hpp"
#include <algorithm>
#include <limits>
#include <llvm/Support/JSON.h>
#include <mutex>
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
struct TraversalState {
  std::string id;
  size_t depth{};
  FlowContext flow;
};
std::string stateKey(const TraversalState &state) {
  std::string key = std::to_string(state.id.size()) + ":" + state.id;
  for (const auto &call : state.flow.calls)
    key += "|" + call.id;
  return key;
}
std::string vertexKey(const TraversalState &state) {
  if (state.flow.calls.empty())
    return state.id;
  return "flow-context:" + digestBytes(stateKey(state));
}
std::optional<TraversalState> advance(const TraversalState &current, const Edge &edge,
                                      Direction dir, bool balanceCalls) {
  TraversalState next{dir == Direction::Outgoing ? edge.to : edge.from, current.depth + 1,
                      current.flow};
  if (balanceCalls) {
    auto context = advanceFlow(current.flow, edge, dir);
    if (!context)
      return {};
    next.flow = std::move(*context);
  }
  return next;
}
} // namespace
std::vector<Symbol> Query::symbolsAt(const Position &pos) const {
  Statement s(storage_.db(), R"(
    WITH hits(id,priority) AS (
      SELECT dst,0 FROM graph_edges WHERE file=?1 AND line=?2 AND col=?3 AND kind='References'
      UNION ALL
      SELECT id,1 FROM symbol_parts WHERE file=?1 AND line=?2 AND col=?3
    )
    SELECT s.* FROM hits JOIN symbol_catalog s ON s.id=hits.id
    WHERE s.kind!='file' AND s.kind NOT LIKE 'flow-%'
    GROUP BY s.id ORDER BY min(priority),s.name,s.id
  )");
  s.bind(1, pos.file);
  s.bind(2, pos.line);
  s.bind(3, pos.column);
  std::vector<Symbol> result;
  while (s.step())
    result.push_back(readSymbol(s));
  return result;
}
std::optional<FlowContext> advanceFlow(const FlowContext &current, const Edge &edge,
                                       Direction dir) {
  auto next = current;
  if (edge.kind != "ValueFlow")
    return next;
  auto metadata = llvm::json::parse(edge.arguments);
  if (!metadata) {
    llvm::consumeError(metadata.takeError());
    return next;
  }
  auto *object = metadata->getAsObject();
  if (!object)
    return next;
  auto operation = object->getString("operation");
  if (!operation)
    return next;
  // A declaration-level field aliases every instance, so crossing it loses call context.
  if (*operation == "field-store" || *operation == "field-load" ||
      (*operation == "initialize" && edge.potential))
    next.calls.clear();
  auto site = object->getString("callsite");
  if (!site || (*operation != "argument" && *operation != "call-result"))
    return next;
  bool enter = dir == Direction::Outgoing ? *operation == "argument" : *operation == "call-result";
  if (enter)
    next.calls.push_back({site->str(), object->getString("call_context").value_or(*site).str()});
  else if (!next.calls.empty()) {
    if (next.calls.back().id != *site)
      return {};
    next.calls.pop_back();
  }
  return next;
}
std::vector<Symbol> Query::named(const std::string &name, size_t limit) const {
  Statement stmt(storage_.db(), "SELECT * FROM symbol_catalog WHERE name=? ORDER BY id LIMIT ?");
  stmt.bind(1, name);
  stmt.bind(2, limit ? static_cast<long long>(limit) : -1LL);
  std::vector<Symbol> matches;
  while (stmt.step())
    matches.push_back(readSymbol(stmt));
  return matches;
}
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
         "AND (? OR kind NOT LIKE 'flow-%' OR ? LIKE 'flow-%') "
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
  s.bind(8, f.includeFlow);
  s.bind(9, f.kind);
  s.bind(10, f.limit ? static_cast<long long>(f.limit) : -1LL);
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
// Reuse the two hot adjacency statements. Parameterized argument filters have
// variable arity and stay uncached to bound memory.
// Scalar subqueries keep STAT4 builds from recompiling the join plan on every bind.
struct Query::Cache {
  std::mutex mutex;
  std::optional<Statement> incoming, outgoing;
};
Query::Query(const Storage &storage) : storage_(storage), cache_(std::make_shared<Cache>()) {}
std::vector<Edge> Query::rawEdges(const std::string &id, Direction dir, const EdgeFilter &f,
                                  const RelationFilter *filter) const {
  std::string sql = "SELECT * FROM graph_relations WHERE ";
  sql += dir == Direction::Outgoing ? "src=(SELECT ?)" : "dst=(SELECT ?)";
  sql += " AND (?='' OR kind=(SELECT ?)) AND (?='' OR instr(args,?)>0) AND (?<0 OR "
         "potential=(SELECT ?)) AND instr(file,?)>0";
  bool target = filter && (!filter->target.empty() || !filter->targetKind.empty() ||
                           !filter->targetType.empty());
  bool context = filter && !filter->context.empty();
  if (target) {
    sql += " AND EXISTS(SELECT 1 FROM symbol_catalog t WHERE t.id=graph_relations.";
    sql += dir == Direction::Incoming ? "src" : "dst";
    sql += " AND instr(t.name,?)>0 AND (?='' OR t.kind=?) AND instr(t.type,?)>0)";
  }
  if (context)
    sql += " AND EXISTS(SELECT 1 FROM symbol_catalog c WHERE c.id=graph_relations.context AND "
           "instr(c.name,?)>0)";
  auto arguments = f.argumentMatches;
  if (f.argumentMatch)
    arguments.push_back(*f.argumentMatch);
  for (size_t i = 0; i < arguments.size(); ++i)
    sql += " AND json_extract(CASE WHEN json_valid(args) THEN args ELSE 'null' "
           "END,?)=?";
  sql += " ORDER BY kind,file,line,col,src,dst,context,type,args,potential LIMIT (SELECT ?)";
  std::optional<Statement> local;
  std::unique_lock lock(cache_->mutex, std::defer_lock);
  bool reusable = arguments.empty() && !target && !context;
  if (reusable)
    lock.lock();
  auto &slot =
      reusable ? (dir == Direction::Outgoing ? cache_->outgoing : cache_->incoming) : local;
  if (!slot)
    slot.emplace(storage_.db(), sql);
  auto &s = *slot;
  s.reset();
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
  if (target) {
    s.bind(next++, filter->target);
    s.bind(next++, filter->targetKind);
    s.bind(next++, filter->targetKind);
    s.bind(next++, filter->targetType);
  }
  if (context)
    s.bind(next++, filter->context);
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
    std::vector<TraversalState> queue{{start, 0, {}}};
    std::unordered_set<std::string> seen{stateKey(queue.front())}, symbols{start};
    for (size_t i = 0; i < queue.size(); ++i) {
      auto node = queue[i];
      if (node.depth >= depth)
        continue;
      for (auto &edge : edges(node.id, dir, f)) {
        auto next = advance(node, edge, dir, f.kind == "ValueFlow");
        if (next && seen.insert(stateKey(*next)).second) {
          if (symbols.insert(next->id).second)
            out.push_back({next->id, next->depth});
          queue.push_back(std::move(*next));
        }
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
    std::vector<TraversalState> queue{{start, 0, {}}};
    constexpr size_t noParent = std::numeric_limits<size_t>::max();
    std::vector<size_t> previous{noParent};
    std::unordered_set<std::string> seen{stateKey(queue.front())};
    for (size_t i = 0; i < queue.size(); ++i) {
      auto node = queue[i];
      if (node.id == goal) {
        for (auto at = i; at != noParent; at = previous[at])
          result.push_back(queue[at].id);
        std::reverse(result.begin(), result.end());
        return;
      }
      if (node.depth >= depth)
        continue;
      for (auto &edge : edges(node.id, Direction::Outgoing, f)) {
        auto next = advance(node, edge, Direction::Outgoing, f.kind == "ValueFlow");
        if (next && seen.insert(stateKey(*next)).second) {
          previous.push_back(i);
          queue.push_back(std::move(*next));
        }
      }
    }
  });
  return result;
}
GraphSlice Query::subgraph(const std::string &start, std::optional<Direction> direction,
                           size_t depth, const EdgeFilter &filter, size_t maxNodes) const {
  GraphSlice graph;
  graph.anchor = start;
  readSnapshot([&] {
    auto root = symbol(start);
    if (!root)
      return;
    graph.vertices.push_back({start, *root, {}});
    std::unordered_set<std::string> included{start};
    auto addDirection = [&](Direction dir) {
      std::vector<TraversalState> queue{{start, 0, {}}};
      std::unordered_set<std::string> visited{stateKey(queue.front())};
      for (size_t i = 0; i < queue.size(); ++i) {
        auto current = queue[i];
        auto currentKey = vertexKey(current);
        if (current.depth >= depth)
          continue;
        for (auto &edge : edges(current.id, dir, filter)) {
          auto next = advance(current, edge, dir, filter.kind == "ValueFlow");
          if (!next)
            continue;
          auto nextKey = vertexKey(*next);
          if (!included.contains(nextKey)) {
            if (maxNodes && included.size() >= maxNodes) {
              graph.truncated = true;
              continue;
            }
            auto neighbor = symbol(next->id);
            if (!neighbor)
              continue;
            included.insert(nextKey);
            std::vector<std::string> frames;
            for (auto &frame : next->flow.calls)
              frames.push_back(frame.label);
            graph.vertices.push_back({nextKey, std::move(*neighbor), std::move(frames)});
          }
          if (dir == Direction::Outgoing)
            graph.arcs.push_back({currentKey, nextKey, std::move(edge)});
          else
            graph.arcs.push_back({nextKey, currentKey, std::move(edge)});
          if (visited.insert(stateKey(*next)).second)
            queue.push_back(std::move(*next));
        }
      }
    };
    if (!direction || *direction == Direction::Incoming)
      addDirection(Direction::Incoming);
    if (!direction || *direction == Direction::Outgoing)
      addDirection(Direction::Outgoing);
  });
  auto key = [](const GraphArc &arc) {
    const auto &edge = arc.relation;
    return std::tie(arc.from, arc.to, edge.kind, edge.position.file, edge.position.line,
                    edge.position.column, edge.context, edge.type, edge.arguments, edge.potential);
  };
  std::sort(graph.arcs.begin(), graph.arcs.end(),
            [&](const GraphArc &a, const GraphArc &b) { return key(a) < key(b); });
  graph.arcs.erase(
      std::unique(graph.arcs.begin(), graph.arcs.end(),
                  [&](const GraphArc &a, const GraphArc &b) { return key(a) == key(b); }),
      graph.arcs.end());
  return graph;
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
  Statement s(storage_.db(), "SELECT * FROM graph_relations ORDER BY "
                             "src,dst,kind,file,line,col,context,type,args,potential");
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
