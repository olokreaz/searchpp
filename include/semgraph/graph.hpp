#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>
namespace semgraph {
enum class RelationKind {
  Calls,
  References,
  Reads,
  Writes,
  Inherits,
  Overrides,
  Constructs,
  Instantiates,
  UsesType,
  Contains,
  Includes,
  PassesArgument,
  Initializes,
  ValueFlow
};
std::string_view relationName(RelationKind kind);
struct Position {
  std::string file;
  int line{}, column{};
};
struct Symbol {
  std::string id, name, kind, type;
  Position position;
  bool definition{};
};
struct Edge {
  std::string from, to, kind;
  Position position;
  std::string context, type, arguments;
  bool potential{};
};
struct GraphVertex {
  std::string id;
  Symbol symbol;
  std::vector<std::string> callContext;
};
struct GraphArc {
  std::string from, to;
  Edge relation;
};
struct GraphSlice {
  std::string anchor;
  std::vector<GraphVertex> vertices;
  std::vector<GraphArc> arcs;
  bool truncated{};
};
struct Dependency {
  std::string path, digest;
};
struct Unit {
  std::string id, file, command;
  std::vector<Symbol> symbols;
  std::vector<Edge> edges;
  std::vector<Dependency> dependencies;
};
struct UnitRecord {
  std::string id, file;
};
struct IndexRun {
  size_t total{}, done{}, skipped{}, failed{};
  long long durationMs{}, peakRssKiB{};
};
struct Stats {
  long long units{}, symbols{}, edges{};
  std::optional<IndexRun> lastRun;
};
} // namespace semgraph
