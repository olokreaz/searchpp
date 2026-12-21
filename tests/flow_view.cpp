#include "../src/tui/flow_view.hpp"
#include <ftxui/dom/node.hpp>
#include <stdexcept>

int main() {
  semgraph::GraphSlice graph;
  graph.anchor = "field";
  for (auto id : {"field", "write", "read", "other"})
    graph.vertices.push_back({id, {id, id, "field", "int"}, {}});
  semgraph::Edge potential;
  potential.potential = true;
  graph.arcs = {{"write", "field", potential},
                {"field", "read", {}},
                {"read", "other", {}},
                {"other", "field", {}},
                {"other", "other", {}}};
  semgraph::FlowView view(std::move(graph));
  auto check = [](bool ok) {
    if (!ok)
      throw std::runtime_error("flow viewport regression");
  };
  auto render = [&](int w, int h) {
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(w), ftxui::Dimension::Fixed(h));
    ftxui::Render(screen, view.render(w, h, 10, "both"));
    auto output = screen.ToString();
    return output.substr(output.find('\n') + 1);
  };
  auto frame = render(100, 25);
  check(frame.contains("▷") && frame.contains("▶") && frame.contains("#0 field") &&
        frame.contains("#2 read"));
  view.follow(false);
  check(view.selected().id == "write");
  view.follow(true);
  view.follow(true);
  check(view.selected().id == "read");
  view.isolate();
  check(!render(80, 24).contains("▷"));
  view.home();
  check(view.selected().id == "field");
  check(render(40, 12).contains("#0 field"));
}
