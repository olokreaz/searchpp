#include "semgraph/filter.hpp"
#include "semgraph/ipc.hpp"
#include <iostream>
#include <llvm/Support/JSON.h>
#include <stdexcept>
namespace semgraph {
namespace {
using namespace llvm::json;
struct Error {
  int code;
  std::string message;
};
Object position(const Position &p) {
  return Object{{"file", p.file}, {"line", p.line}, {"column", p.column}};
}
Object symbol(const Symbol &s) {
  auto o = position(s.position);
  o["id"] = s.id;
  o["kind"] = s.kind;
  o["name"] = s.name;
  o["type"] = s.type;
  o["definition"] = s.definition;
  return o;
}
Object edge(const Edge &e) {
  auto o = position(e.position);
  o["from"] = e.from;
  o["to"] = e.to;
  o["kind"] = e.kind;
  o["potential"] = e.potential;
  o["context"] = e.context;
  o["type"] = e.type;
  if (!e.arguments.empty()) {
    auto parsed = parse(e.arguments);
    if (parsed)
      o["arguments"] = std::move(*parsed);
    else {
      llvm::consumeError(parsed.takeError());
      o["arguments"] = e.arguments;
    }
  }
  return o;
}
std::string field(const Object &p, const char *name, const char *fallback = nullptr) {
  if (auto s = p.getString(name))
    return s->str();
  if (!p.get(name) && fallback)
    return fallback;
  throw std::invalid_argument(std::string("Expected string: ") + name);
}
int number(const Object &p, const char *name, int fallback, int max) {
  if (!p.get(name) && fallback > 0)
    return fallback;
  auto n = p.getInteger(name);
  if (!n || *n < 1 || *n > max)
    throw std::invalid_argument(std::string("Out of range: ") + name);
  return int(*n);
}
Value dispatch(const Query &q, llvm::StringRef method, const Object &p) {
  if (method == "stats") {
    auto stats = q.stats();
    return Object{{"protocol", 1},
                  {"units", int64_t(stats.units)},
                  {"symbols", int64_t(stats.symbols)},
                  {"edges", int64_t(stats.edges)}};
  }
  if (method == "symbols" || method == "at") {
    std::vector<Symbol> results;
    size_t limit = number(p, "limit", 100, 500);
    if (method == "at") {
      results = q.symbolsAt(
          {field(p, "file"), number(p, "line", 0, INT_MAX), number(p, "column", 0, INT_MAX)});
    } else {
      auto f = parseSymbolFilter(field(p, "query", ""), limit);
      if (f.limit)
        limit = std::min(limit, f.limit);
      f.limit = limit + 1;
      results = q.search(f);
    }
    Array items;
    for (auto &s : results) {
      if (items.size() == limit)
        break;
      items.push_back(symbol(s));
    }
    return Object{{"items", std::move(items)}, {"truncated", results.size() > limit}};
  }
  if (method == "relations") {
    auto f = parseRelationFilter(field(p, "query", ""));
    auto id = resolveSymbol(q, f.anchor.empty() ? field(p, "symbol") : f.anchor);
    size_t limit = number(p, "limit", 100, 500);
    if (f.edges.limit)
      limit = std::min(limit, f.edges.limit);
    f.edges.limit = limit + 1;
    Array items;
    bool truncated = false;
    for (auto d : {Direction::Incoming, Direction::Outgoing}) {
      bool incoming = d == Direction::Incoming;
      size_t count = 0;
      for (auto &e : matchingRelations(q, id, d, f)) {
        if (count++ == limit) {
          truncated = true;
          break;
        }
        auto item = edge(e);
        item["direction"] = incoming ? "in" : "out";
        if (auto s = q.symbol(incoming ? e.from : e.to))
          item["target"] = symbol(*s);
        if (auto s = q.symbol(e.context))
          item["contextName"] = s->name;
        items.push_back(std::move(item));
      }
    }
    return Object{{"anchor", symbol(q.symbol(id).value())},
                  {"items", std::move(items)},
                  {"truncated", truncated}};
  }
  if (method == "flow") {
    auto id = resolveSymbol(q, field(p, "symbol"));
    auto dir = field(p, "direction", "both");
    std::optional<Direction> d;
    if (dir == "in")
      d = Direction::Incoming;
    else if (dir == "out")
      d = Direction::Outgoing;
    else if (dir != "both")
      throw std::invalid_argument("Expected in, out or both");
    auto g =
        q.subgraph(id, d, number(p, "depth", 10, 32),
                   EdgeFilter::forRelation(RelationKind::ValueFlow), number(p, "limit", 120, 500));
    Array vertices, arcs;
    for (auto &v : g.vertices) {
      auto item = symbol(v.symbol);
      item["vertex"] = v.id;
      Array frames;
      for (auto &frame : v.callContext)
        frames.push_back(frame);
      item["frames"] = std::move(frames);
      vertices.push_back(std::move(item));
    }
    for (auto &a : g.arcs) {
      auto item = edge(a.relation);
      item["from"] = a.from;
      item["to"] = a.to;
      arcs.push_back(std::move(item));
    }
    return Object{{"anchor", g.anchor},
                  {"vertices", std::move(vertices)},
                  {"arcs", std::move(arcs)},
                  {"truncated", g.truncated}};
  }
  throw Error{-32601, "Unknown method"};
}
} // namespace
void serve(const Query &q, std::istream &in, std::ostream &out) {
  for (std::string line; std::getline(in, line);) {
    Object reply{{"jsonrpc", "2.0"}, {"id", nullptr}};
    auto fail = [&](int code, std::string msg) {
      reply["error"] = Object{{"code", code}, {"message", llvm::json::fixUTF8(msg)}};
    };
    bool notify = false;
    try {
      auto parsed = parse(line);
      if (!parsed) {
        llvm::consumeError(parsed.takeError());
        throw Error{-32700, "Parse error"};
      }
      auto *req = parsed->getAsObject();
      if (!req || req->getString("jsonrpc") != "2.0" || !req->getString("method"))
        throw Error{-32600, "Invalid request"};
      if (auto id = req->get("id")) {
        if (!id->getAsInteger() && !id->getAsString() && !id->getAsNull())
          throw Error{-32600, "Invalid id"};
        reply["id"] = *id;
      } else
        notify = true;
      auto *params = req->getObject("params");
      if (req->get("params") && !params)
        throw Error{-32602, "Expected named parameters"};
      Object empty;
      Value result(nullptr);
      q.readSnapshot(
          [&] { result = dispatch(q, *req->getString("method"), params ? *params : empty); });
      reply["result"] = std::move(result);
    } catch (const Error &e) {
      fail(e.code, e.message);
    } catch (const std::invalid_argument &e) {
      fail(-32602, e.what());
    } catch (const std::exception &e) {
      fail(-32603, e.what());
    }
    if (!notify)
      out << llvm::formatv("{0}", Value(std::move(reply))).str() << '\n' << std::flush;
  }
}
} // namespace semgraph
