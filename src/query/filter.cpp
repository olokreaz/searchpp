#include "semgraph/filter.hpp"
#include <algorithm>
#include <charconv>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/StringSaver.h>
#include <stdexcept>

namespace semgraph {
std::vector<std::string> splitWords(std::string_view text) {
  llvm::BumpPtrAllocator allocator;
  llvm::StringSaver saver(allocator);
  llvm::SmallVector<const char *, 16> tokens;
  llvm::cl::TokenizeGNUCommandLine(llvm::StringRef(text), saver, tokens);
  return {tokens.begin(), tokens.end()};
}

namespace {
size_t number(std::string_view text) {
  size_t value{};
  auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || end != text.data() + text.size())
    throw std::invalid_argument("Expected non-negative integer: " + std::string(text));
  return value;
}
std::pair<std::string, std::string> field(const std::string &token) {
  auto colon = token.find(':');
  if (colon == std::string::npos || token.substr(colon, 2) == "::")
    return {"", token};
  return {token.substr(0, colon), token.substr(colon + 1)};
}
void append(std::string &text, const std::string &word) {
  if (!text.empty())
    text += ' ';
  text += word;
}
} // namespace

SymbolFilter parseSymbolFilter(std::string_view text, size_t limit) {
  SymbolFilter filter;
  filter.limit = limit;
  for (auto &token : splitWords(text)) {
    auto [key, value] = field(token);
    if (key.empty() || key == "name")
      append(filter.text, value);
    else if (key == "kind")
      filter.kind = value == "parameter" ? "param" : value;
    else if (key == "file")
      filter.file = value;
    else if (key == "type")
      filter.type = value;
    else if (key == "scope")
      filter.scope = value;
    else if (key == "flow") {
      if (value != "true" && value != "false")
        throw std::invalid_argument("flow must be true or false");
      filter.includeFlow = value == "true";
    } else if (key == "limit")
      filter.limit = number(value);
    else
      throw std::invalid_argument("Unknown symbol filter: " + key);
  }
  return filter;
}

RelationFilter parseRelationFilter(std::string_view text, size_t limit) {
  RelationFilter filter;
  filter.edges.limit = limit;
  for (auto &token : splitWords(text)) {
    auto [key, value] = field(token);
    if (key.empty() || key == "relation")
      filter.edges.kind = value;
    else if (key == "of")
      filter.anchor = value;
    else if (key == "target")
      filter.target = value;
    else if (key == "target-kind")
      filter.targetKind = value == "parameter" ? "param" : value;
    else if (key == "target-type")
      filter.targetType = value;
    else if (key == "context")
      filter.context = value;
    else if (key == "dir") {
      if (value == "in")
        filter.direction = Direction::Incoming;
      else if (value == "out")
        filter.direction = Direction::Outgoing;
      else if (value == "both")
        filter.direction.reset();
      else
        throw std::invalid_argument("dir must be in, out or both");
    } else if (key == "certainty") {
      if (value == "exact")
        filter.edges.potential = false;
      else if (value == "potential")
        filter.edges.potential = true;
      else if (value == "any")
        filter.edges.potential.reset();
      else
        throw std::invalid_argument("certainty must be exact, potential or any");
    } else if (key == "arg" || key == "arg-text" || key == "arg-type") {
      auto equals = value.find('=');
      if (equals == std::string::npos)
        throw std::invalid_argument("Argument filter requires INDEX=VALUE");
      using Field = EdgeFilter::Argument::Field;
      filter.edges.argumentMatches.push_back(EdgeFilter::Argument{
          number(std::string_view(value).substr(0, equals)), value.substr(equals + 1),
          key == "arg-text"   ? Field::Text
          : key == "arg-type" ? Field::Type
                              : Field::Constant});
    } else if (key == "file")
      filter.edges.file = value;
    else if (key == "limit")
      filter.edges.limit = number(value);
    else
      throw std::invalid_argument("Unknown relation filter: " + key);
  }
  if (!filter.edges.argumentMatches.empty() && filter.edges.kind.empty())
    filter.edges.kind = "Calls";
  if (!filter.edges.kind.empty()) {
    bool found = false;
    for (int i = 0; i <= static_cast<int>(RelationKind::ValueFlow); ++i) {
      auto name = relationName(static_cast<RelationKind>(i));
      if (llvm::StringRef(filter.edges.kind).equals_insensitive(name)) {
        filter.edges.kind = name;
        found = true;
        break;
      }
    }
    if (!found)
      throw std::invalid_argument("Unknown relation kind: " + filter.edges.kind);
  }
  return filter;
}

std::string resolveSymbol(const Query &query, const std::string &nameOrId) {
  if (query.symbol(nameOrId))
    return nameOrId;
  if (nameOrId.empty())
    throw std::invalid_argument("Expected a non-empty symbol ID or name");
  constexpr size_t maxCandidates = 32;
  auto candidates = query.named(nameOrId, maxCandidates + 1);
  if (candidates.size() == 1)
    return candidates.front().id;
  if (candidates.empty())
    throw std::invalid_argument("Unknown symbol: " + nameOrId);
  std::string message = "Ambiguous symbol: " + nameOrId + ". Choose an ID:";
  bool more = candidates.size() > maxCandidates;
  if (more)
    candidates.resize(maxCandidates);
  for (const auto &candidate : candidates)
    message += "\n  " + candidate.id + "  " + candidate.type;
  if (more)
    message += "\n  More matches. Narrow the symbols query.";
  throw std::invalid_argument(message);
}

std::vector<Edge> matchingRelations(const Query &query, const std::string &anchor,
                                    Direction direction, const RelationFilter &filter) {
  if (filter.direction && *filter.direction != direction)
    return {};
  auto options = filter.edges;
  // A virtual target may only exist after override expansion. All other
  // endpoint filters can run inside SQLite before ORDER BY and LIMIT.
  if (options.kind != "Calls" || !options.expandVirtual ||
      (options.potential && !*options.potential))
    return query.rawEdges(anchor, direction, options, &filter);
  bool targetFilter =
      !filter.target.empty() || !filter.targetKind.empty() || !filter.targetType.empty();
  if (targetFilter || !filter.context.empty())
    options.limit = 0;
  auto results = query.edges(anchor, direction, options);
  if (targetFilter || !filter.context.empty())
    std::erase_if(results, [&](const Edge &edge) {
      if (targetFilter) {
        auto symbol = query.symbol(direction == Direction::Incoming ? edge.from : edge.to);
        if (!symbol || symbol->name.find(filter.target) == std::string::npos ||
            (!filter.targetKind.empty() && symbol->kind != filter.targetKind) ||
            symbol->type.find(filter.targetType) == std::string::npos)
          return true;
      }
      if (!filter.context.empty()) {
        auto context = query.symbol(edge.context);
        return !context || context->name.find(filter.context) == std::string::npos;
      }
      return false;
    });
  if (filter.edges.limit && results.size() > filter.edges.limit)
    results.resize(filter.edges.limit);
  return results;
}
} // namespace semgraph
