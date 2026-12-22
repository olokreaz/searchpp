#include "semgraph/filter.hpp"
#include "semgraph/indexer.hpp"
#include "semgraph/ipc.hpp"
#include "semgraph/migrate.hpp"
#include "semgraph/query.hpp"
#include "semgraph/tui.hpp"
#include <chrono>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <sys/resource.h>
#include <thread>
#include <unordered_map>
using namespace semgraph;
int main(int argc, char **argv) try {
  if (argc < 3) {
    std::cerr << "Usage: semgraph DB index compile_commands.json [jobs]\n"
              << "       semgraph OLD_DB migrate NEW_DB\n"
              << "       semgraph DB search [text] [kind] [file] [limit]\n"
              << "       semgraph DB query symbols [expression]\n"
              << "       semgraph DB query relations of:NAME [expression]\n"
              << "       semgraph DB edges ID in|out [kind] [argument]\n"
              << "       semgraph DB calls ID in|out ARG_INDEX VALUE "
                 "[constant|text|type]\n"
              << "       semgraph DB walk ID in|out DEPTH [kind]\n"
              << "       semgraph DB path FROM TO DEPTH [kind]\n"
              << "       semgraph DB flow SYMBOL [in|out|both] [depth] [text|dot] [max-nodes]\n"
              << "       semgraph DB stats|export|tui|bench|serve\n";
    return 1;
  }
  if (std::string_view(argv[2]) == "migrate") {
    if (argc != 4)
      throw std::invalid_argument("Usage: semgraph OLD_DB migrate NEW_DB");
    migrateIndex(argv[1], argv[3]);
    return 0;
  }
  if (std::string_view(argv[2]) == "serve") {
    Storage reader(argv[1], Storage::Mode::ReadOnly);
    serve(Query(reader), std::cin, std::cout);
    return 0;
  }
  Storage db(argv[1]);
  Query q(db);
  std::string cmd = argv[2];
  auto arg = [&](int i) { return i < argc ? std::string(argv[i]) : std::string{}; };
  auto direction = [&](int i) {
    auto value = arg(i);
    if (value == "in")
      return Direction::Incoming;
    if (value == "out")
      return Direction::Outgoing;
    throw std::invalid_argument("Direction must be 'in' or 'out'");
  };
  auto printStats = [&] {
    auto s = q.stats();
    std::cout << "TU " << s.units << " symbols " << s.symbols << " edges " << s.edges << '\n';
    if (s.lastRun) {
      auto &run = *s.lastRun;
      std::cout << "last_index " << run.done << '/' << run.total << " skipped " << run.skipped
                << " failed " << run.failed << " seconds " << run.durationMs / 1000.0
                << " peak_RSS_KiB " << run.peakRssKiB << '\n';
    }
  };
  auto printEdges = [](const std::vector<Edge> &edges) {
    for (auto &e : edges)
      std::cout << e.from << '\t' << e.kind << '\t' << e.to << '\t' << e.position.file << ':'
                << e.position.line << '\t' << (e.potential ? "potential" : "exact") << '\t'
                << e.arguments << '\n';
  };
  if (cmd == "index" && argc >= 4) {
    auto p =
        indexProject(db, arg(3),
                     argc > 4 ? std::stoul(arg(4))
                              : std::max(1u, std::min(4u, std::thread::hardware_concurrency())),
                     [](const Progress &p) {
                       if (!p.diagnostics.empty())
                         std::cerr << p.diagnostics;
                       std::cerr << p.done << '/' << p.total << " skipped=" << p.skipped
                                 << " failed=" << p.failed << " " << p.file << '\n';
                     });
    printStats();
    return p.failed ? 2 : 0;
  }
  if (cmd == "query" && argc >= 4) {
    std::string expression = arg(4);
    if (argc > 5) {
      std::ostringstream stream;
      for (int i = 4; i < argc; ++i)
        stream << std::quoted(arg(i)) << ' ';
      expression = stream.str();
    }
    if (arg(3) == "symbols") {
      std::cout << "ID\tKind\tName\tType\tLocation\n";
      for (auto &s : q.search(parseSymbolFilter(expression)))
        std::cout << s.id << '\t' << s.kind << '\t' << s.name << '\t' << s.type << '\t'
                  << s.position.file << ':' << s.position.line << '\n';
    } else if (arg(3) == "relations") {
      auto filter = parseRelationFilter(expression);
      if (filter.anchor.empty())
        throw std::invalid_argument("Relation query requires of:SYMBOL_NAME or of:SYMBOL_ID");
      auto id = resolveSymbol(q, filter.anchor);
      auto anchor = q.symbol(id);
      std::cout << "Context: " << anchor->name << " (" << anchor->kind << ")\n";
      for (auto direction : {Direction::Incoming, Direction::Outgoing}) {
        if (filter.direction && *filter.direction != direction)
          continue;
        std::cout << (direction == Direction::Incoming ? "Incoming" : "Outgoing") << "\n";
        std::cout << "Relation\tSymbol\tCertainty\tLocation\tArguments\tID\tContext\n";
        for (auto &edge : matchingRelations(q, id, direction, filter)) {
          auto neighbor = q.symbol(direction == Direction::Incoming ? edge.from : edge.to);
          auto context = q.symbol(edge.context);
          std::cout << edge.kind << '\t' << (neighbor ? neighbor->name : "?") << '\t'
                    << (edge.potential ? "potential" : "exact") << '\t' << edge.position.file << ':'
                    << edge.position.line << ':' << edge.position.column << '\t' << edge.arguments
                    << '\t' << (neighbor ? neighbor->id : "") << '\t'
                    << (context ? context->name : edge.context) << '\n';
        }
      }
    } else {
      throw std::invalid_argument("Query context must be symbols or relations");
    }
  } else if (cmd == "flow" && argc >= 4) {
    auto anchor = resolveSymbol(q, arg(3));
    std::optional<Direction> dir;
    if (argc > 4 && arg(4) != "both")
      dir = direction(4);
    auto graph = q.subgraph(anchor, dir, argc > 5 ? std::stoul(arg(5)) : 8,
                            EdgeFilter::forRelation(RelationKind::ValueFlow),
                            argc > 7 ? std::stoul(arg(7)) : 500);
    if (arg(6) == "dot") {
      exportDot(graph, std::cout);
    } else if (arg(6).empty() || arg(6) == "text") {
      std::cout << "Value flow: " << q.symbol(anchor)->name << " · " << graph.vertices.size()
                << " nodes · " << graph.arcs.size() << " edges"
                << (graph.truncated ? " (node limit reached)" : "") << '\n';
      std::unordered_map<std::string, std::string> labels;
      for (const auto &vertex : graph.vertices) {
        auto label = vertex.symbol.name;
        if (!vertex.callContext.empty())
          label += " [via " + vertex.callContext.back() + "]";
        labels.emplace(vertex.id, std::move(label));
      }
      for (const auto &arc : graph.arcs) {
        const auto &edge = arc.relation;
        std::cout << labels.at(arc.from) << " -> " << labels.at(arc.to)
                  << (edge.potential ? " [potential] " : " [exact] ") << edge.arguments << '\t'
                  << edge.position.file << ':' << edge.position.line << '\n';
      }
    } else
      throw std::invalid_argument("Flow format must be text or dot");
  } else if (cmd == "search") {
    for (auto &s : q.search({arg(3), arg(4), arg(5), argc > 6 ? std::stoul(arg(6)) : 100}))
      std::cout << s.id << '\t' << s.kind << '\t' << s.name << '\t' << s.position.file << ':'
                << s.position.line << '\n';
  } else if (cmd == "edges" && argc >= 5) {
    printEdges(q.edges(arg(3), direction(4), {arg(5), arg(6)}));
  } else if (cmd == "calls" && argc >= 7) {
    using Field = EdgeFilter::Argument::Field;
    EdgeFilter filter;
    filter.kind = "Calls";
    filter.argumentMatch = EdgeFilter::Argument{std::stoul(arg(5)), arg(6),
                                                arg(7) == "text"   ? Field::Text
                                                : arg(7) == "type" ? Field::Type
                                                                   : Field::Constant};
    printEdges(q.edges(arg(3), direction(4), filter));
  } else if (cmd == "walk" && argc >= 6) {
    for (auto &v : q.walk(arg(3), direction(4), std::stoul(arg(5)), {arg(6)}))
      std::cout << v.depth << '\t' << v.id << '\n';
  } else if (cmd == "path" && argc >= 6) {
    for (auto &id :
         q.path(resolveSymbol(q, arg(3)), resolveSymbol(q, arg(4)), std::stoul(arg(5)), {arg(6)}))
      std::cout << id << '\n';
  } else if (cmd == "stats")
    printStats();
  else if (cmd == "export")
    exportJson(q, std::cout);
  else if (cmd == "bench") {
    auto symbols = q.search({.limit = 1000});
    size_t count = 0;
    auto queryStart = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; ++i)
      for (auto &s : symbols)
        count += q.edges(s.id, Direction::Outgoing).size();
    auto elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - queryStart).count();
    queryStart = std::chrono::steady_clock::now();
    size_t matches = 0;
    for (int i = 0; i < 100; ++i)
      matches += q.search({"calc"}).size();
    auto searchElapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - queryStart).count();
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    std::cout << "adjacency_queries " << symbols.size() * 10 << " results " << count << " seconds "
              << elapsed << " search_queries 100 matches " << matches << " search_seconds "
              << searchElapsed << " peak_RSS_KiB " << usage.ru_maxrss << '\n';
  }
#ifdef SEMGRAPH_TUI
  else if (cmd == "tui")
    runTui(q);
#endif
  else {
    std::cerr << "Unknown or incomplete command\n";
    return 1;
  }
  return 0;
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
