#pragma once
#include "semgraph/query.hpp"
#include <iosfwd>
namespace semgraph {
void exportJson(const Query &, std::ostream &);
}
