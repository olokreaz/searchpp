#pragma once
#include "semgraph/query.hpp"

namespace semgraph {
struct RelationFilter {
  EdgeFilter edges;
  std::optional<Direction> direction;
  std::string anchor, target, targetKind, targetType, context;
};

SymbolFilter parseSymbolFilter(std::string_view, size_t limit = 100);
RelationFilter parseRelationFilter(std::string_view, size_t limit = 0);
std::vector<Edge> matchingRelations(const Query &, const std::string &anchor, Direction,
                                    const RelationFilter &);
std::string resolveSymbol(const Query &, const std::string &nameOrId);
std::vector<std::string> splitWords(std::string_view);
} // namespace semgraph
