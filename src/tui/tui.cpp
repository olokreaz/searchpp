#include "semgraph/tui.hpp"
#include "flow_view.hpp"
#include "semgraph/filter.hpp"
#include "source_cursor.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ftxui/component/component.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/terminal.hpp>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_set>

namespace semgraph {
namespace {
using namespace ftxui;
const Color base = Color::RGB(30, 30, 46), mantle = Color::RGB(24, 24, 37),
            surface = Color::RGB(49, 50, 68), overlay = Color::RGB(108, 112, 134),
            normal = Color::RGB(205, 214, 244), mauve = Color::RGB(203, 166, 247),
            blue = Color::RGB(137, 180, 250), green = Color::RGB(166, 227, 161),
            peach = Color::RGB(250, 179, 135), red = Color::RGB(243, 139, 168),
            teal = Color::RGB(148, 226, 213), yellow = Color::RGB(249, 226, 175);

Color symbolColor(std::string_view kind) {
  if (kind == "flow-return")
    return mauve;
  if (kind == "flow-cast")
    return blue;
  if (kind == "flow-field-write" || kind == "flow-field-read")
    return peach;
  if (kind.starts_with("flow-"))
    return green;
  if (kind.find("method") != std::string_view::npos ||
      kind.find("function") != std::string_view::npos)
    return blue;
  if (kind.find("class") != std::string_view::npos ||
      kind.find("struct") != std::string_view::npos || kind == "type" || kind == "enum")
    return yellow;
  if (kind == "field" || kind == "variable" || kind == "parameter")
    return teal;
  if (kind == "macro")
    return peach;
  return mauve;
}
Color edgeColor(const Edge &edge) {
  if (edge.potential)
    return yellow;
  if (edge.kind == "ValueFlow")
    return teal;
  if (edge.kind == "Writes" || edge.kind == "Initializes")
    return peach;
  if (edge.kind == "Calls" || edge.kind == "Constructs")
    return green;
  if (edge.kind == "Inherits" || edge.kind == "Overrides" || edge.kind == "Instantiates")
    return mauve;
  return blue;
}
std::string location(const Position &pos) {
  return pos.file.empty()
             ? "No physical declaration"
             : pos.file + ":" + std::to_string(pos.line) + ":" + std::to_string(pos.column);
}
std::string openEditor(const Position &pos) {
  if (pos.file.empty() || !std::filesystem::is_regular_file(pos.file))
    return "No readable source file at this position";
  const char *env = std::getenv("VISUAL");
  if (!env || !*env)
    env = std::getenv("EDITOR");
  auto args = splitWords(env && *env ? env : "vi");
  if (args.empty())
    return "EDITOR is empty";
  auto editor = std::filesystem::path(args.front()).filename().string();
  if (editor == "code" || editor == "code-insiders" || editor == "codium") {
    args.emplace_back("--goto");
    args.push_back(location(pos));
  } else {
    if (editor == "vim" || editor == "nvim")
      args.push_back("+call cursor(" + std::to_string(std::max(1, pos.line)) + "," +
                     std::to_string(std::max(1, pos.column)) + ")");
    else if (editor == "nano")
      args.push_back("+" + std::to_string(std::max(1, pos.line)) + "," +
                     std::to_string(std::max(1, pos.column)));
    else if (editor == "emacs" || editor == "emacsclient")
      args.push_back("+" + std::to_string(std::max(1, pos.line)) + ":" +
                     std::to_string(std::max(0, pos.column - 1)));
    else if (editor == "vi" || editor == "view")
      args.push_back("+" + std::to_string(std::max(1, pos.line)));
    args.push_back(pos.file);
  }
  std::vector<char *> argv;
  for (auto &arg : args)
    argv.push_back(arg.data());
  argv.push_back(nullptr);
  auto pid = fork();
  if (pid == 0) {
    execvp(argv.front(), argv.data());
    _exit(127);
  }
  if (pid < 0)
    return "Could not start editor";
  int status{};
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR)
      return "Could not wait for editor";
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
    return "Editor exited unsuccessfully";
  return "Returned from " + editor;
}
} // namespace

void runTui(const Query &query) {
  using namespace ftxui;
  auto screen = ScreenInteractive::Fullscreen();
  std::string symbolSearch, relationSearch, draft, status;
  SymbolFilter symbolFilter;
  symbolFilter.limit = 500;
  RelationFilter relationFilter;
  relationFilter.edges.limit = 200;
  std::vector<Symbol> symbols;
  std::vector<std::string> labels, relations;
  struct Row {
    Edge edge;
    std::string target, key;
    int depth;
  };
  std::vector<Row> rows;
  std::unordered_set<std::string> expanded;
  std::vector<std::string> history;
  std::string selectedId, sourceFile;
  std::vector<std::string> sourceLines;
  int selected = 0, relation = 0, cursor = 0;
  bool incoming = true, outgoing = true, searching = false, relationMode = false, help = false;
  bool pendingG = false, sourceMode = false;
  SourceCursor sourceCursor;
  std::string flowAnchor;
  auto stats = query.stats();
  std::optional<FlowView> flow;
  bool showCode = true;
  int depth = 10, direction = 0;
  auto loadFlow = [&] {
    std::optional<semgraph::Direction> dir;
    if (direction)
      dir = direction == 1 ? semgraph::Direction::Incoming : semgraph::Direction::Outgoing;
    auto slice = query.subgraph(flowAnchor, dir, depth,
                                EdgeFilter::forRelation(RelationKind::ValueFlow), 120);
    if (!slice.vertices.empty())
      flow.emplace(std::move(slice));
    else
      flow.reset();
  };
  InputOption inputOptions;
  inputOptions.cursor_position = &cursor;
  inputOptions.multiline = false;
  auto input = Input(&draft, "Search...", inputOptions);
  auto symbolOptions = MenuOption::Vertical();
  symbolOptions.entries_option.transform = [&](const EntryState &state) {
    auto kind =
        state.index >= 0 && state.index < int(symbols.size()) ? symbols[state.index].kind : "";
    auto row = hbox(text(state.active ? " ▸ " : "   ") | color(mauve),
                    text(state.label) | color(symbolColor(kind)) | flex);
    return state.active ? row | bgcolor(surface) | bold : row;
  };
  auto relationOptions = MenuOption::Vertical();
  relationOptions.entries_option.transform = [&](const EntryState &state) {
    auto hue = state.index >= 0 && state.index < int(rows.size())
                   ? edgeColor(rows[state.index].edge)
                   : overlay;
    auto row = hbox(text(state.active ? " ▸ " : "   ") | color(mauve),
                    text(state.label) | color(hue) | flex);
    return state.active ? row | bgcolor(surface) | bold : row;
  };
  auto menu = Menu(&labels, &selected, symbolOptions);
  auto tree = Menu(&relations, &relation, relationOptions);
  auto controls = Container::Vertical({input, Container::Horizontal({menu, tree})});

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
  };
  auto rebuild = [&] {
    rows.clear();
    relations.clear();
    auto add = [&](auto &&self, const std::string &id, semgraph::Direction dir, int depth,
                   const std::string &prefix, std::unordered_set<std::string> visited,
                   const FlowContext &flowContext) -> void {
      if (depth > 8 || !visited.insert(id).second)
        return;
      size_t index = 0;
      for (auto &edge : matchingRelations(query, id, dir, relationFilter)) {
        std::optional<FlowContext> nextFlow = flowContext;
        if (relationFilter.edges.kind == "ValueFlow")
          nextFlow = advanceFlow(flowContext, edge, dir);
        if (!nextFlow)
          continue;
        auto target = dir == semgraph::Direction::Incoming ? edge.from : edge.to;
        auto key = prefix + "/" + std::to_string(index++);
        auto symbol = query.symbol(target);
        auto name = symbol ? symbol->name : target;
        auto mark = expanded.contains(key) ? "▾ " : "▸ ";
        relations.push_back(std::string(depth * 2, ' ') + mark +
                            (dir == semgraph::Direction::Incoming ? "← " : "→ ") + edge.kind +
                            "  " + name + (edge.potential ? "  ~" : ""));
        rows.push_back({edge, target, key, depth});
        if (expanded.contains(key))
          self(self, target, dir, depth + 1, key, visited, *nextFlow);
      }
    };
    if (!selectedId.empty()) {
      if (incoming)
        add(add, selectedId, semgraph::Direction::Incoming, 0, "in", {}, {});
      if (outgoing)
        add(add, selectedId, semgraph::Direction::Outgoing, 0, "out", {}, {});
    }
    if (relations.empty())
      relations.push_back("No matching relations");
    relation = std::clamp(relation, 0, int(relations.size()) - 1);
  };
  auto refresh = [&] {
    symbols = query.search(symbolFilter);
    labels.clear();
    for (const auto &s : symbols) {
      auto name = s.kind == "file" ? std::filesystem::path(s.name).filename().string() : s.name;
      labels.push_back(s.kind + "  " + name);
    }
    auto it = std::find_if(symbols.begin(), symbols.end(),
                           [&](const Symbol &s) { return s.id == selectedId; });
    if (it != symbols.end())
      selected = static_cast<int>(it - symbols.begin());
    else if (!symbols.empty()) {
      selected = 0;
      choose(symbols.front().id, false);
    } else {
      selected = 0;
      selectedId.clear();
      labels.push_back("No matching symbols");
    }
    rebuild();
  };
  auto validRow = [&] { return relation >= 0 && relation < int(rows.size()); };
  auto position = [&] {
    if (tree->Focused() && validRow())
      return rows[relation].edge.position;
    auto symbol = query.symbol(selectedId);
    return symbol ? symbol->position : Position{};
  };
  auto beginSearch = [&] {
    relationMode = tree->Focused() && !sourceMode;
    draft.clear();
    cursor = 0;
    searching = true;
    sourceMode = false;
    status.clear();
    input->TakeFocus();
  };
  auto endSearch = [&] {
    searching = false;
    (relationMode ? tree : menu)->TakeFocus();
  };
  refresh();
  menu->TakeFocus();
  auto renderer = Renderer(controls, [&] {
    if (flow) {
      auto sz = Terminal::Size();
      return flow->render(sz.dimx - 2, sz.dimy - 2, depth,
                          direction == 0   ? "both"
                          : direction == 1 ? "in"
                                           : "out",
                          showCode) |
             color(normal) | bgcolor(base) | border;
    }
    if (!searching && menu->Focused() && !sourceMode && selected >= 0 &&
        selected < int(symbols.size()) && symbols[selected].id != selectedId) {
      choose(symbols[selected].id, true);
      rebuild();
    }
    auto symbol = query.symbol(selectedId);
    Elements details, source;
    if (symbol) {
      details = {text(symbol->name) | bold | color(mauve),
                 text(symbol->kind + "  " + symbol->type) | color(teal),
                 text(location(symbol->position)) | color(overlay)};
      if (tree->Focused() && validRow()) {
        const auto &edge = rows[relation].edge;
        details.push_back(
            text(edge.kind + (edge.potential ? "  potential  " : "  exact  ") + edge.type) |
            color(edgeColor(edge)));
        if (!edge.arguments.empty())
          details.push_back(text(edge.arguments) | color(yellow));
        if (auto context = query.symbol(edge.context))
          details.push_back(text("Context: " + context->name) | color(blue));
      }
    }
    auto pos = position();
    if (pos.file != sourceFile) {
      sourceFile = pos.file;
      sourceLines.clear();
      std::ifstream in(pos.file);
      std::string line;
      while (std::getline(in, line))
        sourceLines.push_back(std::move(line));
    }
    auto sz = Terminal::Size();
    if (sourceMode) {
      sourceCursor.sync(query, sourceFile, sourceLines);
      return sourceCursor.render(sourceLines, sz.dimx - 2, sz.dimy - 2) | color(normal) |
             bgcolor(base) | border;
    }
    int start = std::clamp(pos.line - 4, 1, std::max(1, int(sourceLines.size()) - 8));
    for (int n = start; n < start + 9 && n <= int(sourceLines.size()); ++n) {
      auto row = hbox(text(" " + std::to_string(n) + "  ") | color(overlay),
                      text(sourceLines[n - 1]) | color(normal) | flex);
      source.push_back(n == pos.line ? row | bgcolor(surface) | bold : row);
    }
    auto title = [&](std::string value, bool focused) {
      return text(" " + value + " ") | bold | color(focused ? mantle : mauve) |
             bgcolor(focused ? mauve : mantle);
    };
    auto directionLabel = incoming && outgoing ? "both" : incoming ? "in" : "out";
    auto queryLine = hbox(text(" / " + std::string(relationMode ? "relations" : "symbols") + " ") |
                              color(mantle) | bgcolor(teal) | bold,
                          input->Render() | flex | bgcolor(surface));
    auto header =
        hbox(text(" SEARCHPP ") | bgcolor(mauve) | color(mantle) | bold,
             text("  " + std::to_string(stats.units) + " TU  ·  " + std::to_string(stats.symbols) +
                  " symbols  ·  " + std::to_string(stats.edges) + " edges") |
                 color(overlay) | flex,
             text(searching ? " SEARCH " : " NORMAL ") | bgcolor(searching ? teal : green) |
                 color(mantle) | bold);
    auto run = stats.lastRun ? " Last index " + std::to_string(stats.lastRun->done) + "/" +
                                   std::to_string(stats.lastRun->total) + "  skipped " +
                                   std::to_string(stats.lastRun->skipped) + "  errors " +
                                   std::to_string(stats.lastRun->failed) + "  " +
                                   std::to_string(stats.lastRun->durationMs) + " ms"
                             : " No index run";
    int available = std::max(2, sz.dimx - 3);
    int leftWidth = available * ((tree->Focused() || (searching && relationMode)) ? 32 : 68) / 100;
    auto panels = hbox(
        vbox(title("Symbols · " + std::to_string(symbols.size()), menu->Focused() && !sourceMode),
             text(symbolSearch.empty() ? " / all symbols" : " / " + symbolSearch) | color(overlay),
             menu->Render() | vscroll_indicator | yframe | flex) |
            size(WIDTH, EQUAL, leftWidth),
        separator() | color(surface),
        vbox(title("Relations · " + std::string(directionLabel) + " · " +
                       std::to_string(rows.size()),
                   tree->Focused() && !sourceMode),
             text(symbol ? " of: " + symbol->name : " No selected symbol") | color(teal),
             text(relationSearch.empty() ? " / all relations" : " / " + relationSearch) |
                 color(overlay),
             tree->Render() | vscroll_indicator | yframe | flex) |
            size(WIDTH, EQUAL, available - leftWidth));
    Elements layout{header,
                    text(run) | color(stats.lastRun && stats.lastRun->failed ? red : overlay),
                    separator() | color(surface)};
    if (help) {
      layout.push_back(
          vbox(text(" Search") | color(mauve) | bold,
               text(" / in symbols: compute kind:instance-method file:a.cpp type:int"),
               text(" / in symbols: kind:parameter scope:demo::invoke"),
               text(" / in relations: Calls dir:in target:invoke "
                    "certainty:potential"),
               text(" / in relations: Calls arg:0=42   arg-text:0=expression   "
                    "arg-type:0=int"),
               text(" / in relations: Writes target-kind:field   PassesArgument "
                    "target-kind:parameter"),
               text(" Quotes group spaces: type:\"int (int)\". / Enter clears; Up "
                    "recalls last query."),
               text(" Navigation: j/k  gg/G  Ctrl+D/U  h/l  Tab  Enter  Ctrl+O"),
               text(" v opens the value-flow graph. Enter selects the node in the browser."),
               text(" f toggles value flow around the selected symbol (inputs and outputs)."),
               text(" o opens occurrence at EDITOR / VISUAL; O opens symbol "
                    "declaration."),
               text(" p opens source cursor, d changes direction, r refreshes, + "
                    "loads more, q quits."),
               text(" ? or Esc closes help.") | color(overlay)) |
          bgcolor(surface) | border);
    }
    layout.push_back(panels | flex);
    layout.push_back(separator() | color(surface));
    layout.push_back(vbox(std::move(details)));
    layout.push_back(title("Source · " + location(pos), sourceMode));
    layout.push_back(vbox(std::move(source)) | size(HEIGHT, LESS_THAN, 9));
    if (searching)
      layout.push_back(queryLine);
    if (!status.empty())
      layout.push_back(text(" " + status) | color(peach));
    layout.push_back(
        text(searching ? " Enter apply · Esc cancel · Up recall · Ctrl+U clear · F1 help"
                       : " / search   p source   v graph   j/k move   h/l expand   Enter follow   "
                         "Ctrl+O back   o/O editor   ? help   q quit") |
        color(overlay));
    return vbox(std::move(layout)) | color(normal) | bgcolor(base) | border;
  });
  auto app = CatchEvent(renderer, [&](Event event) {
    if (flow) {
      if (event == Event::Escape || event == Event::Character('v') ||
          event == Event::Character('q'))
        flow.reset();
      else if (event == Event::CtrlC)
        screen.ExitLoopClosure()();
      else if (event == Event::Character('0'))
        flow->home();
      else if (event == Event::Character('p'))
        showCode = !showCode;
      else if (event == Event::Character(' '))
        flow->isolate();
      else if (event == Event::Character('j') || event == Event::ArrowDown)
        flow->step(1);
      else if (event == Event::Character('k') || event == Event::ArrowUp)
        flow->step(-1);
      else if (event == Event::Character('h') || event == Event::ArrowLeft)
        flow->follow(false);
      else if (event == Event::Character('l') || event == Event::ArrowRight)
        flow->follow(true);
      else if (event == Event::Character('o') || event == Event::Character('O')) {
        screen.WithRestoredIO([&] { status = openEditor(flow->selected().symbol.position); })();
        flow->invalidateSource();
        sourceFile.clear();
      } else if (event == Event::Return) {
        choose(flow->selected().symbol.id, true);
        flow.reset();
        sourceMode = false;
        tree->TakeFocus();
        rebuild();
      } else if (event == Event::Character('d')) {
        direction = (direction + 1) % 3;
        loadFlow();
      } else if (event == Event::Character('+') || event == Event::Character('-')) {
        depth = std::clamp(depth + (event == Event::Character('+') ? 1 : -1), 1, 32);
        loadFlow();
      }
      return true;
    }
    if (sourceMode) {
      if (event == Event::Escape || event == Event::Character('p') ||
          event == Event::Character('q'))
        sourceMode = false;
      else if (event == Event::CtrlC)
        screen.ExitLoopClosure()();
      else if (event == Event::Character('o')) {
        screen.WithRestoredIO([&] { status = openEditor(sourceCursor.position()); })();
        sourceFile.clear();
      } else if (event == Event::Character('v') || event == Event::Return) {
        if (auto target = sourceCursor.target()) {
          if (event == Event::Character('v')) {
            flowAnchor = target->id;
            loadFlow();
          } else {
            choose(target->id, true);
            sourceMode = false;
            tree->TakeFocus();
            rebuild();
          }
        }
      } else if (event == Event::Character('g')) {
        if (pendingG)
          sourceCursor.reset({sourceFile, 1, 1});
        pendingG = !pendingG;
        return true;
      } else if (sourceCursor.move(event, sourceLines))
        sourceCursor.sync(query, sourceFile, sourceLines);
      pendingG = false;
      return true;
    }
    if (!help && !searching && event == Event::Character('v') && !selectedId.empty()) {
      flowAnchor = selectedId;
      loadFlow();
      return true;
    }
    if (help) {
      if (event == Event::Character('?') || event == Event::Escape || event == Event::F1) {
        help = false;
        return true;
      }
      return true;
    }
    if (searching) {
      if (event == Event::F1) {
        help = true;
        return true;
      }
      if (event == Event::Escape) {
        endSearch();
        return true;
      }
      if (event == Event::Return) {
        try {
          if (relationMode) {
            auto parsed = parseRelationFilter(draft, relationFilter.edges.limit);
            if (!parsed.anchor.empty()) {
              choose(resolveSymbol(query, parsed.anchor), true);
            }
            if (parsed.direction) {
              incoming = *parsed.direction == semgraph::Direction::Incoming;
              outgoing = !incoming;
            } else
              incoming = outgoing = true;
            parsed.anchor.clear();
            relationFilter = std::move(parsed);
            relationSearch = draft;
            expanded.clear();
            relation = 0;
            rebuild();
          } else {
            symbolFilter = parseSymbolFilter(draft, symbolFilter.limit);
            symbolSearch = draft;
            refresh();
          }
          status.clear();
          endSearch();
        } catch (const std::exception &error) {
          status = error.what();
        }
        return true;
      }
      if (event == Event::CtrlU) {
        draft.clear();
        cursor = 0;
        return true;
      }
      if (event == Event::ArrowUp) {
        draft = relationMode ? relationSearch : symbolSearch;
        cursor = static_cast<int>(draft.size());
        return true;
      }
      return false;
    }
    if (event == Event::Character('?') || event == Event::F1) {
      help = true;
      return true;
    }
    if (event == Event::Character('/')) {
      beginSearch();
      return true;
    }
    if (event == Event::Character('q') || event == Event::CtrlC) {
      screen.ExitLoopClosure()();
      return true;
    }
    if (event == Event::Escape) {
      sourceMode = false;
      menu->TakeFocus();
      return true;
    }
    if (event == Event::Tab || event == Event::TabReverse) {
      sourceMode = false;
      (tree->Focused() ? menu : tree)->TakeFocus();
      return true;
    }
    if (event == Event::Character('p')) {
      sourceCursor.reset(position());
      sourceMode = true;
      pendingG = false;
      return true;
    }
    if (event == Event::Character('d') || event == Event::F2) {
      if (incoming && outgoing)
        outgoing = false;
      else if (incoming) {
        incoming = false;
        outgoing = true;
      } else
        incoming = true;
      relationFilter.direction.reset();
      expanded.clear();
      rebuild();
      return true;
    }
    if (event == Event::Character('f')) {
      bool enabled = relationFilter.edges.kind == "ValueFlow";
      relationSearch = enabled ? "" : "ValueFlow";
      relationFilter = parseRelationFilter(relationSearch, relationFilter.edges.limit);
      incoming = outgoing = true;
      expanded.clear();
      relation = 0;
      sourceMode = false;
      rebuild();
      tree->TakeFocus();
      return true;
    }
    if (event == Event::Character('r') || event == Event::F5) {
      stats = query.stats();
      sourceFile.clear();
      refresh();
      return true;
    }
    if (event == Event::Character('+') || event == Event::F4) {
      if (tree->Focused()) {
        if (relationFilter.edges.limit)
          relationFilter.edges.limit += 200;
        rebuild();
      } else {
        if (symbolFilter.limit)
          symbolFilter.limit += 500;
        refresh();
      }
      return true;
    }
    if (event == Event::CtrlO || event == Event::Backspace || event == Event::F3) {
      if (!history.empty()) {
        auto id = history.back();
        history.pop_back();
        choose(id, false);
        rebuild();
        tree->TakeFocus();
      }
      return true;
    }
    if (event == Event::Character('o') || event == Event::Character('O')) {
      auto pos = position();
      if (event == Event::Character('O'))
        if (auto symbol = query.symbol(selectedId))
          pos = symbol->position;
      screen.WithRestoredIO([&] { status = openEditor(pos); })();
      sourceFile.clear();
      return true;
    }
    int delta = 0;
    if (event == Event::Character('j') || event == Event::Character('n') ||
        event == Event::ArrowDown)
      delta = 1;
    if (event == Event::Character('k') || event == Event::Character('N') || event == Event::ArrowUp)
      delta = -1;
    if (event == Event::CtrlD || event == Event::PageDown)
      delta = 10;
    if (event == Event::CtrlU || event == Event::PageUp)
      delta = -10;
    bool top = event == Event::Character('g') && pendingG;
    bool bottom = event == Event::Character('G');
    pendingG = event == Event::Character('g') && !pendingG;
    if (event == Event::Character('g') && !top)
      return true;
    if (delta || top || bottom) {
      auto &index = tree->Focused() ? relation : selected;
      int count = tree->Focused() ? int(relations.size()) : int(labels.size());
      index = std::clamp(top ? 0 : bottom ? count - 1 : index + delta, 0, std::max(0, count - 1));
      return true;
    }
    if (event == Event::Character('h') || event == Event::ArrowLeft) {
      if (tree->Focused() && validRow()) {
        if (expanded.erase(rows[relation].key)) {
          rebuild();
          return true;
        }
        if (rows[relation].depth > 0) {
          auto key = rows[relation].key;
          auto parent = key.substr(0, key.rfind('/'));
          auto it = std::find_if(rows.begin(), rows.end(),
                                 [&](const Row &row) { return row.key == parent; });
          if (it != rows.end())
            relation = static_cast<int>(it - rows.begin());
          return true;
        }
      }
      sourceMode = false;
      menu->TakeFocus();
      return true;
    }
    if (event == Event::Character('l') || event == Event::ArrowRight ||
        event == Event::Character(' ')) {
      if (tree->Focused() && validRow()) {
        auto key = rows[relation].key;
        if (expanded.contains(key)) {
          if (event == Event::Character(' ')) {
            expanded.erase(key);
            rebuild();
          } else if (relation + 1 < int(rows.size()) &&
                     rows[relation + 1].depth > rows[relation].depth)
            ++relation;
        } else {
          expanded.insert(key);
          rebuild();
        }
      } else {
        sourceMode = false;
        tree->TakeFocus();
      }
      return true;
    }
    if (event == Event::Return) {
      if (tree->Focused() && validRow()) {
        choose(rows[relation].target, true);
        rebuild();
      } else
        tree->TakeFocus();
      return true;
    }
    return false;
  });
  screen.Loop(app);
}
} // namespace semgraph
