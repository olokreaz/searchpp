#pragma once
#include "semgraph/query.hpp"
#include <iosfwd>
namespace semgraph {
void exportJson(const Query &, std::ostream &);
void exportDot(const GraphSlice &, std::ostream &);
} // namespace semgraph
