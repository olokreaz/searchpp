#pragma once
#include "semgraph/query.hpp"
#include <iosfwd>
namespace semgraph {
void serve(const Query &, std::istream &, std::ostream &);
void exportJson(const Query &, std::ostream &);
void exportDot(const GraphSlice &, std::ostream &);
} // namespace semgraph
