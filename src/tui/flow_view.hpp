#pragma once
#include "semgraph/graph.hpp"
#include <ftxui/dom/elements.hpp>

namespace semgraph {
class FlowView {
  struct Node {
    int rank{}, row{};
    std::vector<int> in, out;
  };
  struct Link {
    int from, to;
    bool potential;
  };
  GraphSlice graph;
  std::vector<Node> nodes;
  std::vector<Link> links;
  std::vector<int> order;
  bool isolated{};
  std::string sourceFile;
  std::vector<std::string> sourceLines;
  int current{}, previous{-1};

public:
  explicit FlowView(GraphSlice);
  const GraphVertex &selected() const {
    return graph.vertices.at(current);
  }
  void isolate() {
    isolated = !isolated;
  }
  void step(int delta);
  void follow(bool forward);
  void home() {
    current = 0;
    previous = -1;
  }
  ftxui::Element render(int width, int height, int depth, std::string direction,
                        bool showCode = true);
  void invalidateSource() {
    sourceFile.clear();
    sourceLines.clear();
  }
};
} // namespace semgraph
