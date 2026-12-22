#include "flow_view.hpp"
#include "source_cursor.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <ftxui/screen/string.hpp>
#include <map>
#include <numeric>
#include <stdexcept>
#include <unordered_map>

namespace semgraph {
using namespace ftxui;
FlowView::FlowView(GraphSlice slice) : graph(std::move(slice)), nodes(graph.vertices.size()) {
  if (nodes.empty())
    throw std::invalid_argument("Flow graph has no anchor");
  std::unordered_map<std::string, int> ids;
  for (int i = 0; i < int(nodes.size()); ++i)
    ids.emplace(graph.vertices[i].id, i);
  for (auto &arc : graph.arcs) {
    int a = ids.at(arc.from), b = ids.at(arc.to);
    links.push_back({a, b, arc.relation.potential});
    nodes[a].out.push_back(b);
    nodes[b].in.push_back(a);
  }
  // Signed distance to the anchor. Each contextual vertex occupies one slot.
  std::vector<int> queue{0};
  std::map<int, std::vector<int>> columns;
  columns[0] = {0};
  for (size_t i = 0; i < queue.size(); ++i) {
    int id = queue[i];
    auto &node = nodes[id];
    for (int dir : {-1, 1}) {
      if (node.rank * dir < 0)
        continue;
      for (int next : dir < 0 ? node.in : node.out) {
        if (!next || nodes[next].rank)
          continue;
        nodes[next].rank = node.rank + dir;
        columns[node.rank + dir].push_back(next);
        queue.push_back(next);
      }
    }
  }
  for (int i = 1; i < int(nodes.size()); ++i)
    if (!nodes[i].rank)
      columns[0].push_back(i);
  for (auto &[rank, ids] : columns) {
    int row = -4 * (int(ids.size()) / 2);
    for (int id : ids) {
      nodes[id].row = row;
      row += 4;
      order.push_back(id);
    }
  }
}
void FlowView::step(int delta) {
  int i = std::find(order.begin(), order.end(), current) - order.begin();
  current = order[std::clamp(i + delta, 0, int(order.size()) - 1)];
  previous = -1;
}
void FlowView::follow(bool forward) {
  const auto &neighbors = forward ? nodes[current].out : nodes[current].in;
  if (neighbors.empty())
    return;
  int next =
      std::ranges::find(neighbors, previous) != neighbors.end() ? previous : neighbors.front();
  previous = current;
  current = next;
}

Element FlowView::render(int width, int height, int depth, std::string direction, bool showCode) {
  const auto mint = Color::RGB(148, 226, 213), gold = Color::RGB(249, 226, 175),
             pink = Color::RGB(203, 166, 247), dim = Color::RGB(108, 112, 134),
             blue = Color::RGB(137, 180, 250), surface = Color::RGB(49, 50, 68),
             dark = Color::RGB(24, 24, 37);
  int w = std::max(16, width), h = std::max(1, height - 5);
  bool side = width >= 105;
  int codeWidth = side ? std::min(width - 62, width * 2 / 5) : width;
  int codeHeight = side ? h : std::clamp(h / 3, 3, 10);
  showCode = showCode && (side || h >= 9);
  if (showCode) {
    if (side)
      w -= codeWidth + 1;
    else
      h -= codeHeight + 1;
  }
  int card = std::clamp((w - 14) / 3, 15, 28), pitch = card + 7;
  auto x = [&](int i) { return (w - card) / 2 + (nodes[i].rank - nodes[current].rank) * pitch; };
  auto y = [&](int i) { return h / 2 + nodes[i].row - nodes[current].row; };
  struct Cell {
    int mask{};
    int priority{};
    bool potential{};
    bool arrow{};
  };
  std::vector<Cell> grid(w * h);
  auto put = [&](int col, int row, int mask, int priority, bool potential, bool arrow = false) {
    if (col < 0 || col >= w || row < 0 || row >= h)
      return;
    auto &c = grid[row * w + col];
    c.mask |= mask;
    c.arrow |= arrow;
    if (priority > c.priority || (priority == c.priority && potential)) {
      c.priority = priority;
      c.potential = potential;
    }
  };
  // Bitmask ports: up, right, down, left. Back edges are also shown by ID below.
  for (auto [a, b, potential] : links) {
    int start = x(a) + card, end = x(b) - 1, ay = y(a), by = y(b);
    int priority = (a == current || b == current) ? 2 : 1;
    if (isolated && priority == 1)
      continue;
    auto segment = [&](int l, int t, int r, int u) {
      int dx = (r > l) - (r < l), dy = (u > t) - (u < t);
      int bit = dx > 0 ? 2 : dx < 0 ? 8 : dy > 0 ? 4 : 1;
      while (l != r || t != u) {
        put(l, t, bit, priority, potential);
        l += dx;
        t += dy;
        put(l, t, bit == 8 ? 2 : bit == 2 ? 8 : bit == 1 ? 4 : 1, priority, potential);
      }
    };
    if (end > start && end - start < pitch) {
      int mid = start + 3;
      segment(start, ay, mid, ay);
      segment(mid, ay, mid, by);
      segment(mid, by, end, by);
    } else {
      // The second rows below centers are free between the three-line cards at four-line intervals.
      int lane = ay + 2;
      segment(start, ay, start + 1, ay);
      segment(start + 1, ay, start + 1, lane);
      segment(start + 1, lane, end - 1, lane);
      segment(end - 1, lane, end - 1, by);
      segment(end - 1, by, end, by);
    }
    put(end, by, 8, priority, potential, true);
  }
  std::vector<std::vector<int>> visible(h);
  for (int id : order)
    if (x(id) >= 0 && x(id) + card <= w)
      for (int row = y(id) - 1; row <= y(id) + 1; ++row)
        if (row >= 0 && row < h)
          visible[row].push_back(id);
  auto fit = [](std::string value, int length) {
    for (char &c : value)
      if (static_cast<unsigned char>(c) < 32)
        c = ' ';
    auto glyphs = Utf8ToGlyphs(value);
    if (int(glyphs.size()) <= length)
      return value + std::string(length - glyphs.size(), ' ');
    int last = length - 1;
    if (last && glyphs[last].empty())
      --last;
    return std::accumulate(glyphs.begin(), glyphs.begin() + last, std::string{}) + "…" +
           std::string(length - 1 - last, ' ');
  };
  static const char *lines[] = {" ", "│", "─", "└", "│", "│", "┌", "├",
                                "─", "┘", "─", "┴", "┐", "┤", "┬", "┼"};
  Elements rows;
  for (int row = 0; row < h; ++row) {
    Elements cells;
    int col = 0;
    auto wires = [&](int until) {
      while (col < until) {
        auto c = grid[row * w + col];
        std::string s;
        do {
          auto &p = grid[row * w + col++];
          s += p.arrow ? (p.potential ? "▷" : "▶") : lines[p.mask];
        } while (col < until && grid[row * w + col].priority == c.priority &&
                 grid[row * w + col].potential == c.potential);
        cells.push_back(text(s) | color(c.priority == 2 ? (c.potential ? gold : mint) : dim));
      }
    };
    for (int id : visible[row]) {
      wires(x(id));
      auto &sym = graph.vertices[id].symbol;
      auto label = "#" + std::to_string(id) + " " + sym.name;
      std::string line;
      if (row < y(id))
        line = "╭" + fit(" " + sym.kind, card - 2) + "╮";
      else if (row == y(id))
        line = "│" + fit(label, card - 2) + "│";
      else
        line = "╰" +
               fit(" " + std::filesystem::path(sym.position.file).filename().string() + ":" +
                       std::to_string(sym.position.line) + " " + sym.type,
                   card - 2) +
               "╯";
      auto hue = id == 0                              ? gold
                 : sym.kind == "flow-cast"            ? blue
                 : sym.kind.starts_with("flow-field") ? pink
                                                      : mint;
      auto item = text(line);
      cells.push_back(id == current ? item | color(dark) | bgcolor(pink) | bold
                                    : item | color(hue) | bgcolor(surface));
      col += card;
    }
    wires(w);
    rows.push_back(hbox(std::move(cells)));
  }
  auto &v = selected();
  auto &s = v.symbol;
  auto body = vbox(std::move(rows));
  if (showCode) {
    const auto &pos = s.position;
    if (sourceFile != pos.file) {
      sourceFile = pos.file;
      sourceLines.clear();
      std::ifstream in(sourceFile);
      for (std::string line; std::getline(in, line);)
        sourceLines.push_back(std::move(line));
    }
    auto title = " " + std::filesystem::path(pos.file).filename().string() + ":" +
                 std::to_string(pos.line) + ":" + std::to_string(pos.column);
    Element code;
    if (pos.line < 1 || pos.line > int(sourceLines.size()))
      code = text(" Source unavailable") | color(dim);
    else {
      SourceCursor preview;
      preview.reset(pos);
      code = preview.excerpt(sourceLines, codeWidth, std::max(1, codeHeight - 1));
    }
    auto panel = vbox(text(title) | color(mint) | bold, code | flex);
    if (side)
      body = hbox(body | size(WIDTH, EQUAL, w), separator() | color(dim),
                  panel | size(WIDTH, EQUAL, codeWidth));
    else
      body = vbox(body | size(HEIGHT, EQUAL, h), separator() | color(dim),
                  panel | size(HEIGHT, EQUAL, codeHeight));
  }
  std::string neighbors;
  for (auto [a, b, p] : links)
    if (a == current || b == current)
      neighbors += std::string(a == current ? " →" : " ←") + (p ? "~" : "") + "#" +
                   std::to_string(a == current ? b : a);
  auto header = (isolated ? " DIRECT  " : " VALUE FLOW  ") + direction + "  depth " +
                std::to_string(depth) + "   " + std::to_string(nodes.size()) + " nodes · " +
                std::to_string(links.size()) + " edges" + (graph.truncated ? "  LIMIT" : "") +
                "    ▶ exact  ▷ potential";
  return vbox(
      text(header) | color(gold) | bold, body | flex,
      text(" #" + std::to_string(current) + " " + s.name + "  " + s.type + neighbors) |
          color(pink) | bold,
      text(" " + s.position.file + ":" + std::to_string(s.position.line)) | color(blue),
      text(v.callContext.empty() ? " Root: " + graph.vertices.front().symbol.name
                                 : " via " + v.callContext.back()) |
          color(mint),
      text(" j/k move  h/l follow  p code  Space isolate  0 root  +/- depth  d dir  o edit  Esc") |
          color(dim));
}
} // namespace semgraph
