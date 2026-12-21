#include "semgraph/ipc.hpp"
#include <filesystem>
#include <llvm/Support/JSON.h>
#include <ostream>

namespace semgraph {
namespace {
std::string quote(std::string_view text) {
  std::string result = "\"";
  for (char c : text) {
    if (c == '\\' || c == '"')
      result += '\\';
    if (c == '\n')
      result += "\\n";
    else if (c != '\r')
      result += c;
  }
  return result + '"';
}
std::string location(const Position &position) {
  if (position.file.empty())
    return {};
  return std::filesystem::path(position.file).filename().string() + ":" +
         std::to_string(position.line) + ":" + std::to_string(position.column);
}
std::string operation(const Edge &edge) {
  if (edge.kind != "ValueFlow")
    return edge.kind;
  auto metadata = llvm::json::parse(edge.arguments);
  if (!metadata) {
    llvm::consumeError(metadata.takeError());
    return edge.kind;
  }
  if (auto *obj = metadata->getAsObject())
    if (auto op = obj->getString("operation")) {
      std::string result = op->str();
      if (auto detail = obj->getString("detail"))
        result += " · " + detail->str();
      return result;
    }
  return edge.kind;
}
std::string_view hue(const Symbol &symbol) {
  if (symbol.kind == "field")
    return "#f9e2af";
  if (symbol.kind == "param")
    return "#94e2d5";
  if (symbol.kind == "flow-return")
    return "#cba6f7";
  if (symbol.kind == "flow-field-write" || symbol.kind == "flow-field-read")
    return "#fab387";
  if (symbol.kind == "flow-cast")
    return "#89b4fa";
  if (symbol.kind == "flow-call-result")
    return "#a6e3a1";
  return "#cdd6f4";
}
} // namespace

void exportDot(const GraphSlice &graph, std::ostream &out) {
  out << "digraph value_flow {\n"
      << "  graph "
         "[rankdir=TB,bgcolor=\"#1e1e2e\",fontcolor=\"#cdd6f4\",fontname=\"sans-serif\",labelloc=t,"
      << "label=" << quote(graph.truncated ? "Value flow (node limit reached)" : "Value flow")
      << "];\n"
      << "  node "
         "[shape=box,style=\"rounded,filled\",fillcolor=\"#313244\",fontcolor=\"#cdd6f4\",fontname="
         "\"sans-serif\"];\n"
      << "  edge [fontname=\"sans-serif\",fontsize=9,fontcolor=\"#cdd6f4\"];\n";
  for (const auto &vertex : graph.vertices) {
    const auto &symbol = vertex.symbol;
    auto name = symbol.name;
    if (name.size() > 140)
      name = llvm::json::fixUTF8(std::string_view(name).substr(0, 137)) + "…";
    auto label = name + "\n" + symbol.kind + (symbol.type.empty() ? "" : " : " + symbol.type);
    auto pos = location(symbol.position);
    if (!pos.empty())
      label += "\n" + pos;
    if (!vertex.callContext.empty())
      label += "\nvia " + vertex.callContext.back();
    out << "  " << quote(vertex.id) << " [label=" << quote(label)
        << ",tooltip=" << quote(symbol.name) << ",color=" << quote(hue(symbol));
    if (vertex.id == graph.anchor)
      out << ",penwidth=3,fillcolor=\"#45475a\"";
    out << "];\n";
  }
  for (const auto &arc : graph.arcs) {
    const auto &edge = arc.relation;
    auto label = operation(edge);
    auto pos = location(edge.position);
    if (!pos.empty())
      label += "\n" + pos;
    out << "  " << quote(arc.from) << " -> " << quote(arc.to) << " [label=" << quote(label)
        << ",color=" << quote(edge.potential ? "#f9e2af" : "#94e2d5")
        << (edge.potential ? ",style=dashed" : "") << "];\n";
  }
  out << "}\n";
}
} // namespace semgraph
