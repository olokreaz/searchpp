#include "semgraph/graph.hpp"
#include <stdexcept>

namespace semgraph {
std::string_view relationName(RelationKind kind) {
  switch (kind) {
  case RelationKind::Calls:
    return "Calls";
  case RelationKind::References:
    return "References";
  case RelationKind::Reads:
    return "Reads";
  case RelationKind::Writes:
    return "Writes";
  case RelationKind::Inherits:
    return "Inherits";
  case RelationKind::Overrides:
    return "Overrides";
  case RelationKind::Constructs:
    return "Constructs";
  case RelationKind::Instantiates:
    return "Instantiates";
  case RelationKind::UsesType:
    return "UsesType";
  case RelationKind::Contains:
    return "Contains";
  case RelationKind::Includes:
    return "Includes";
  case RelationKind::PassesArgument:
    return "PassesArgument";
  case RelationKind::Initializes:
    return "Initializes";
  case RelationKind::ValueFlow:
    return "ValueFlow";
  }
  throw std::invalid_argument("Unknown relation kind");
}
} // namespace semgraph
