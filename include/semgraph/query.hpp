#pragma once
#include "semgraph/storage.hpp"
#include <functional>
#include <memory>
#include <optional>
namespace semgraph {
struct SymbolFilter {
  std::string text, kind, file;
  size_t limit{100};
  std::string type;
  std::string scope;
  bool includeFlow{};
};
struct EdgeFilter {
  std::string kind, argument;
  std::optional<bool> potential;
  size_t limit{};
  struct Argument {
    size_t index;
    std::string value;
    enum class Field { Constant, Text, Type } field{Field::Constant};
  };
  std::optional<Argument> argumentMatch;
  bool expandVirtual{true};
  std::string file;
  std::vector<Argument> argumentMatches;
  static EdgeFilter forRelation(RelationKind relation) {
    EdgeFilter filter;
    filter.kind = relationName(relation);
    return filter;
  }
};
enum class Direction { Outgoing, Incoming };
struct FlowContext {
  struct Frame {
    std::string id, label;
  };
  std::vector<Frame> calls;
};
std::optional<FlowContext> advanceFlow(const FlowContext &, const Edge &, Direction);
struct Visit {
  std::string id;
  size_t depth;
};
class Query {
  const Storage &storage_;
  struct Cache;
  std::shared_ptr<Cache> cache_;
  std::vector<Edge> rawEdges(const std::string &, Direction, const EdgeFilter &,
                             const struct RelationFilter * = nullptr) const;
  friend std::vector<Edge> matchingRelations(const Query &, const std::string &, Direction,
                                             const struct RelationFilter &);

public:
  explicit Query(const Storage &storage);
  std::vector<Symbol> search(const SymbolFilter & = {}) const;
  std::vector<Symbol> named(const std::string &name, size_t limit) const;
  std::optional<Symbol> symbol(const std::string &) const;
  std::vector<Symbol> symbolsAt(const Position &) const;
  std::vector<Edge> edges(const std::string &, Direction, const EdgeFilter & = {}) const;
  std::vector<Visit> walk(const std::string &, Direction, size_t depth,
                          const EdgeFilter & = {}) const;
  std::vector<std::string> path(const std::string &, const std::string &, size_t depth,
                                const EdgeFilter & = {}) const;
  GraphSlice subgraph(const std::string &, std::optional<Direction>, size_t depth,
                      const EdgeFilter &, size_t maxNodes = 500) const;
  Stats stats() const {
    return storage_.stats();
  }
  std::vector<Symbol> allSymbols() const;
  std::vector<Edge> allEdges() const;
  void visitSymbols(const std::function<void(const Symbol &)> &) const;
  void visitEdges(const std::function<void(const Edge &)> &) const;
  void readSnapshot(const std::function<void()> &) const;
};
} // namespace semgraph
