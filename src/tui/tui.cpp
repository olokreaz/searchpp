#include "semgraph/tui.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <ftxui/component/component.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <unordered_set>
namespace semgraph {
void runTui(const Query &query) {
  using namespace ftxui;
  auto screen = ScreenInteractive::Fullscreen();
  std::string textFilter, kindFilter, fileFilter, relationFilter, previousRelation;
  SymbolFilter previous;
  std::vector<Symbol> symbols;
  std::vector<std::string> labels, relations;
  struct Row {
    Edge edge;
    std::string target;
    std::string key;
  };
  std::vector<Row> rows;
  std::unordered_set<std::string> expanded;
  std::vector<std::string> history;
  std::string selectedId;
  int selected = 0, relation = 0, sourceOffset = 0;
  size_t searchLimit = 500, edgeLimit = 200;
  std::string sourceFile;
  std::vector<std::string> sourceLines;
  int sourceLine = 0;
  bool incoming = true, outgoing = true;
  auto input = Input(&textFilter, "Symbol name");
  auto kind = Input(&kindFilter, "Kind");
  auto file = Input(&fileFilter, "File");
  auto menu = Menu(&labels, &selected);
  auto tree = Menu(&relations, &relation);
  auto edgeKind = Input(&relationFilter, "Relation kind");
  auto controls = Container::Vertical(
      {input, kind, file, Container::Horizontal({menu, Container::Vertical({edgeKind, tree})})});
  auto choose = [&](std::string id, bool record) {
    if (id == selectedId)
      return;
    if (record && !selectedId.empty())
      history.push_back(selectedId);
    selectedId = std::move(id);
    auto it = std::find_if(symbols.begin(), symbols.end(),
                           [&](const Symbol &s) { return s.id == selectedId; });
    if (it != symbols.end())
      selected = static_cast<int>(it - symbols.begin());
    expanded.clear();
    relation = 0;
    sourceOffset = 0;
  };
  auto rebuild = [&] {
    rows.clear();
    relations.clear();
    auto add = [&](auto &&self, const std::string &id, Direction dir, int depth,
                   const std::string &prefix, std::unordered_set<std::string> visited) -> void {
      if (depth > 8 || !visited.insert(id).second)
        return;
      EdgeFilter filter;
      filter.kind = relationFilter;
      filter.limit = edgeLimit;
      size_t index = 0;
      for (auto &e : query.edges(id, dir, filter)) {
        auto target = dir == Direction::Incoming ? e.from : e.to;
        auto key = prefix + "/" + std::to_string(index++);
        auto symbol = query.symbol(target);
        auto name = symbol ? symbol->name : target;
        relations.push_back(std::string(depth * 2, ' ') + (expanded.contains(key) ? "- " : "+ ") +
                            (dir == Direction::Incoming ? "← " : "→ ") + e.kind + " " + name +
                            (e.potential ? " [?]" : ""));
        rows.push_back({e, target, key});
        if (expanded.contains(key))
          self(self, target, dir, depth + 1, key, visited);
      }
    };
    if (incoming)
      add(add, selectedId, Direction::Incoming, 0, "in", {});
    if (outgoing)
      add(add, selectedId, Direction::Outgoing, 0, "out", {});
    if (relations.empty())
      relations.push_back("(no relations)");
    relation = std::clamp(relation, 0, int(relations.size()) - 1);
  };
  bool first = true;
  auto stats = query.stats();
  auto renderer = Renderer(controls, [&] {
    if (first || textFilter != previous.text || kindFilter != previous.kind ||
        fileFilter != previous.file) {
      first = false;
      previous = {textFilter, kindFilter, fileFilter, searchLimit};
      symbols = query.search(previous);
      labels.clear();
      for (auto &s : symbols) {
        auto name = s.kind == "file" ? std::filesystem::path(s.name).filename().string() : s.name;
        labels.push_back(s.kind + "  " + name);
      }
      auto current = std::find_if(symbols.begin(), symbols.end(),
                                  [&](const Symbol &s) { return s.id == selectedId; });
      if (current != symbols.end())
        selected = static_cast<int>(current - symbols.begin());
      else if (!symbols.empty()) {
        selected = 0;
        choose(symbols.front().id, false);
      } else {
        selected = 0;
        selectedId.clear();
        labels.push_back("(no matching symbols)");
      }
      rebuild();
    }
    if (relationFilter != previousRelation) {
      previousRelation = relationFilter;
      expanded.clear();
      rebuild();
    }
    if (menu->Focused() && !symbols.empty() && selected >= 0 && selected < int(symbols.size()) &&
        symbols[selected].id != selectedId) {
      choose(symbols[selected].id, true);
      rebuild();
    }
    auto symbol = query.symbol(selectedId);
    Elements details, source;
    if (symbol) {
      details = {text(symbol->name) | bold, text(symbol->kind + " " + symbol->type),
                 text(symbol->position.file.empty()
                          ? "No physical declaration"
                          : symbol->position.file + ":" + std::to_string(symbol->position.line))};
      Position pos = symbol->position;
      if (tree->Focused() && relation >= 0 && relation < int(rows.size())) {
        const auto &edge = rows[relation].edge;
        pos = edge.position;
        details.push_back(text(edge.kind + (edge.potential ? " (potential) " : " ") + edge.type +
                               " " + edge.arguments));
        details.push_back(
            text(pos.file + ":" + std::to_string(pos.line) + ":" + std::to_string(pos.column)) |
            dim);
      }
      if (pos.file != sourceFile) {
        sourceFile = pos.file;
        sourceLines.clear();
        std::ifstream in(pos.file);
        std::string line;
        while (std::getline(in, line))
          sourceLines.push_back(std::move(line));
        sourceOffset = 0;
      }
      if (pos.line != sourceLine) {
        sourceLine = pos.line;
        sourceOffset = 0;
      }
      int start = std::clamp(pos.line - 4 + sourceOffset, 1,
                             std::max(1, static_cast<int>(sourceLines.size()) - 8));
      for (int number = start; number < start + 9 && number <= static_cast<int>(sourceLines.size());
           ++number) {
        auto row = text(std::to_string(number) + "  " + sourceLines[number - 1]);
        source.push_back(number == pos.line ? row | inverted : row);
      }
    }
    return vbox({text("cpp-semgraph  |  TU " + std::to_string(stats.units) + "  symbols " +
                      std::to_string(stats.symbols) + "  edges " + std::to_string(stats.edges)) |
                     bold,
                 stats.lastRun ? text("Last index " + std::to_string(stats.lastRun->done) + "/" +
                                      std::to_string(stats.lastRun->total) + "  skipped " +
                                      std::to_string(stats.lastRun->skipped) + "  errors " +
                                      std::to_string(stats.lastRun->failed) + "  " +
                                      std::to_string(stats.lastRun->durationMs) + " ms  RSS " +
                                      std::to_string(stats.lastRun->peakRssKiB / 1024) + " MiB")
                               : text("No indexing run recorded"),
                 hbox(text("Search "), input->Render() | flex, text("  Kind "),
                      kind->Render() | flex, text("  File "), file->Render() | flex),
                 separator(),
                 hbox(vbox(text("Symbols (" + std::to_string(symbols.size()) + ")") | bold,
                           menu->Render() | vscroll_indicator | frame | flex) |
                          size(WIDTH, EQUAL, 42),
                      separator(),
                      vbox(text(incoming && outgoing ? "Relations (both)"
                                : incoming           ? "Relations (incoming)"
                                                     : "Relations (outgoing)") |
                               bold,
                           edgeKind->Render() | border,
                           tree->Render() | vscroll_indicator | frame | flex) |
                          flex) |
                     flex,
                 separator(), vbox(std::move(details)), separator(),
                 vbox(std::move(source)) | frame | size(HEIGHT, LESS_THAN, 10), separator(),
                 text("Tab  ↑↓  Space expand  Enter open  F2 direction  F3 back"),
                 text("F4 more results  F5 refresh  PgUp/PgDn source  Esc quit")}) |
           border;
  });
  auto app = CatchEvent(renderer, [&](Event event) {
    if (event == Event::Escape) {
      screen.ExitLoopClosure()();
      return true;
    }
    if (event == Event::F2) {
      if (incoming && outgoing)
        outgoing = false;
      else if (incoming) {
        incoming = false;
        outgoing = true;
      } else
        incoming = true;
      rebuild();
      return true;
    }
    if (event == Event::F5) {
      stats = query.stats();
      first = true;
      sourceFile.clear();
      return true;
    }
    if (event == Event::F4) {
      if (tree->Focused()) {
        edgeLimit += 200;
        rebuild();
      } else {
        searchLimit += 500;
        first = true;
      }
      return true;
    }
    if (event == Event::PageDown) {
      sourceOffset += 10;
      return true;
    }
    if (event == Event::PageUp) {
      sourceOffset -= 10;
      return true;
    }
    if ((event == Event::F3 || event == Event::Special("\x1b[1;3D")) && !history.empty()) {
      auto id = history.back();
      history.pop_back();
      choose(id, false);
      rebuild();
      tree->TakeFocus();
      return true;
    }
    if (tree->Focused() && relation >= 0 && relation < int(rows.size())) {
      if (event == Event::Character(' ')) {
        auto key = rows[relation].key;
        if (!expanded.erase(key))
          expanded.insert(key);
        rebuild();
        return true;
      }
      if (event == Event::Return) {
        choose(rows[relation].target, true);
        rebuild();
        return true;
      }
    }
    return false;
  });
  screen.Loop(app);
}
} // namespace semgraph
