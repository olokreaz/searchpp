#include "semgraph/filter.hpp"
#include "semgraph/indexer.hpp"
#include "semgraph/query.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace semgraph;
void require(bool v, const char *msg) {
  if (!v)
    throw std::runtime_error(msg);
}
int main(int argc, char **argv) {
  require(argc == 3, "fixture and working directory arguments");
  fs::path src = argv[1], dst = argv[2];
  fs::create_directories(dst);
  for (auto &file : fs::directory_iterator(src))
    fs::copy_file(file.path(), dst / file.path().filename(), fs::copy_options::overwrite_existing);
  auto writeDatabase = [&](bool includeB = true, std::string extraA = {}) {
    std::ofstream cc(dst / "compile_commands.json");
    cc << "[";
    for (auto name : {std::string("a.cpp"), std::string("b.cpp")}) {
      if (name == "b.cpp") {
        if (!includeB)
          break;
        cc << ",";
      }
      cc << "{\"directory\":" << std::quoted(dst.string()) << ",\"file\":" << std::quoted(name)
         << ",\"arguments\":[\"clang++\",\"-std=c++26\",\"-c\"," << std::quoted(name);
      if (name == "a.cpp" && !extraA.empty())
        cc << "," << std::quoted(extraA);
      cc << "]}";
    }
    cc << "]";
  };
  writeDatabase();
  auto dbPath = (dst / "test.sqlite").string();
  fs::remove(dbPath);
  Storage db(dbPath);
  Query q(db);
  auto index = [&] { return indexProject(db, (dst / "compile_commands.json").string(), 2); };
  auto p = index();
  require(p.failed == 0 && p.done == 2, "index failed");
  auto at = [&](int column) { return q.symbolsAt({(dst / "b.cpp").string(), 6, column}); };
  require(at(8).size() == 1 && at(8).front().name == "demo::A::a", "field at cursor");
  require(at(22).size() == 1 && at(22).front().kind == "param", "argument at cursor");
  require(at(12).size() == 1 && at(12).front().name == "demo::transform", "callee at cursor");
  require(at(10).empty(), "assignment is not a symbol");
  auto base = q.search({"demo::Base", "struct"});
  require(base.size() == 1, "dedup Base");
  auto over = q.search({"demo::overloaded"});
  require(over.size() == 2, "overloads");
  auto selectedMethod =
      q.search(parseSymbolFilter("compute kind:instance-method file:a.cpp type:\"int (int)\""));
  require(selectedMethod.size() == 1 && selectedMethod[0].name == "demo::Derived::compute",
          "named symbol filters");
  auto parameters = q.search(parseSymbolFilter("kind:parameter scope:demo::invoke type:int"));
  require(parameters.size() == 1 && parameters[0].name == "n", "parameter owner context");
  auto fields = q.search(parseSymbolFilter("kind:field type:int"));
  require(!fields.empty(), "field query");
  auto relationQuery =
      parseRelationFilter("of:main calls dir:out arg:0=42 arg-type:0=int certainty:potential "
                          "target-kind:function target:overloaded context:main");
  auto matching = matchingRelations(q, resolveSymbol(q, relationQuery.anchor), Direction::Outgoing,
                                    relationQuery);
  require(matching.size() == 1, "combined named relation filters");
  require(matchingRelations(q, resolveSymbol(q, relationQuery.anchor), Direction::Incoming,
                            relationQuery)
              .empty(),
          "relation direction context");
  bool ambiguous = false;
  try {
    resolveSymbol(q, "demo::overloaded");
  } catch (const std::invalid_argument &) {
    ambiguous = true;
  }
  require(ambiguous, "ambiguous overload requires an ID");
  require(q.search({"demo::localHelper"}).size() == 2, "TU-local linkage");
  auto total = q.search({"demo::total"});
  require(total.size() == 1, "total");
  require(!q.edges(total[0].id, Direction::Incoming, {"Writes"}).empty(), "writes");
  require(!q.edges(base[0].id, Direction::Incoming, {"Inherits"}).empty(), "inheritance");
  auto flowFilter = EdgeFilter::forRelation(RelationKind::ValueFlow);
  auto field = resolveSymbol(q, "demo::A::a");
  auto setter = resolveSymbol(q, "demo::fooA") + ":param:0";
  auto pointerSetter = resolveSymbol(q, "demo::fooAPtr") + ":param:0";
  auto getter = resolveSymbol(q, "demo::A::GetA::return");
  auto transformedGetter = resolveSymbol(q, "demo::A::GetTransformed::return");
  auto ignored = resolveSymbol(q, "demo::fooIgnore") + ":param:0";
  auto directFlow = q.path(setter, field, 8, flowFilter);
  require(directFlow.size() == 4, "parameter -> cast -> field write -> field");
  require(q.symbol(directFlow[1])->kind == "flow-cast", "cast kept in flow");
  require(q.symbol(directFlow[2])->kind == "flow-field-write", "field write occurrence kept");
  auto callFlow = q.path(pointerSetter, field, 16, flowFilter);
  require(!callFlow.empty(), "cross-TU parameter -> transform -> field");
  require(
      std::any_of(callFlow.begin(), callFlow.end(),
                  [&](const std::string &id) { return q.symbol(id)->kind == "flow-call-result"; }),
      "call result occurrence kept");
  auto getterFlow = q.path(field, getter, 8, flowFilter);
  require(getterFlow.size() == 3 && q.symbol(getterFlow[1])->kind == "flow-field-read",
          "field -> read occurrence -> getter return");
  require(!q.path(field, transformedGetter, 16, flowFilter).empty(),
          "field -> transform -> getter return");
  auto setterResult = q.search(parseSymbolFilter("kind:flow-call-result scope:demo::fooAPtr"));
  require(setterResult.size() == 1, "setter call result");
  require(q.path(field, setterResult.front().id, 16, flowFilter).empty(),
          "field read in getter must not return through another callsite");
  require(q.path(ignored, field, 16, flowFilter).empty(),
          "unused argument must not acquire invented result flow");
  auto lambdaReturn = resolveSymbol(q, "demo::lambdaFlow::return");
  auto lambdaInput = resolveSymbol(q, "demo::lambdaFlow") + ":param:0";
  auto lambdaInputs = q.edges(lambdaReturn, Direction::Incoming, flowFilter);
  require(lambdaInputs.size() == 1 &&
              q.symbol(lambdaInputs.front().from)->kind == "flow-call-result",
          "lambda body return must belong to lambda");
  require(!q.path(lambdaInput, lambdaReturn, 12, flowFilter).empty(), "lambda value flow");
  auto graph = q.subgraph(field, {}, 12, flowFilter);
  require(graph.vertices.size() > 10 && graph.arcs.size() > 10, "actual graph slice");
  auto transformFormal = resolveSymbol(q, "demo::transform") + ":param:0";
  auto contexts =
      std::count_if(graph.vertices.begin(), graph.vertices.end(), [&](const GraphVertex &vertex) {
        return vertex.symbol.id == transformFormal && !vertex.callContext.empty();
      });
  require(contexts >= 2, "graph keeps different transform calls as different vertices");
  require(q.subgraph(field, {}, 12, flowFilter, 2).truncated, "graph node limit");
  require(q.search(parseSymbolFilter("kind:flow-cast")).size() > 0, "flow node query");
  auto edges = q.allEdges();
  for (const auto &edge : edges)
    require(q.symbol(edge.from).has_value() && q.symbol(edge.to).has_value(),
            "graph endpoint integrity");
  auto containerEdges =
      q.edges(base[0].id, Direction::Incoming, EdgeFilter::forRelation(RelationKind::Contains));
  require(containerEdges.size() == 1, "shared header edge deduplication");
  for (auto kind :
       {"Calls", "References", "Reads", "Writes", "Overrides", "Constructs", "Includes", "Contains",
        "PassesArgument", "Instantiates", "UsesType", "Initializes", "ValueFlow"}) {
    bool found = false;
    for (auto &e : edges)
      if (e.kind == kind)
        found = true;
    require(found, kind);
  }
  auto main = q.search({"main", "function"});
  require(main.size() == 1, "main");
  EdgeFilter callFilter;
  callFilter.kind = "Calls";
  callFilter.argumentMatch = EdgeFilter::Argument{0, "42"};
  auto indirect = q.edges(main[0].id, Direction::Outgoing, callFilter);
  require(!indirect.empty(), "argument lookup");
  for (auto &e : indirect)
    require(e.potential, "indirect call is potential");
  callFilter.argumentMatch = EdgeFilter::Argument{0, "hello"};
  auto stringCalls = q.edges(main[0].id, Direction::Outgoing, callFilter);
  require(stringCalls.size() == 1 && !stringCalls[0].potential, "string constant argument");
  require(!q.search({"std::array"}).empty(), "reference to system template");
  auto baseMethod = q.search({"demo::Base::compute"});
  require(baseMethod.size() == 1, "base method");
  auto virtualCalls = q.edges(baseMethod[0].id, Direction::Incoming, {"Calls"});
  require(virtualCalls.size() == 1 && virtualCalls[0].potential, "virtual dispatch");
  auto derivedMethod = q.search({"demo::Derived::compute"});
  require(derivedMethod.size() == 1, "derived method");
  auto derivedCalls = q.edges(derivedMethod[0].id, Direction::Incoming, {"Calls"});
  require(std::any_of(derivedCalls.begin(), derivedCalls.end(),
                      [](const Edge &e) { return e.potential; }),
          "potential calls through overrides");
  require(std::any_of(derivedCalls.begin(), derivedCalls.end(),
                      [](const Edge &e) { return !e.potential; }),
          "Clang devirtualization on known concrete object");
  auto caller = q.search({"demo::invoke", "function"});
  require(caller.size() == 1, "caller");
  require(q.path(main[0].id, baseMethod[0].id, 3, {"Calls"}).size() == 3, "call path");
  require(q.walk(base[0].id, Direction::Incoming, 2, {"Inherits"}).size() == 2, "inheritance walk");
  require(index().skipped == 2, "unchanged TU skipped");
  {
    std::ofstream source(dst / "a.cpp", std::ios::app);
    source << "\nint newFunction() { return 7; }\n";
  }
  p = index();
  require(p.failed == 0 && p.skipped == 1, "source-only invalidation");
  require(q.search({"newFunction"}).size() == 1, "added function");
  fs::copy_file(src / "a.cpp", dst / "a.cpp", fs::copy_options::overwrite_existing);
  p = index();
  require(p.failed == 0 && p.skipped == 1, "source-only removal");
  require(q.search({"newFunction"}).empty(), "stale function removed");
  {
    std::ofstream source(dst / "a.cpp", std::ios::app);
    source << "\n#error deliberate test failure\n";
  }
  p = index();
  require(p.failed == 1 && p.skipped == 1, "failed TU reported");
  require(q.stats().lastRun && q.stats().lastRun->failed == 1, "failed run persisted");
  require(q.search({"demo::Derived::compute"}).size() == 1, "last committed TU retained");
  fs::copy_file(src / "a.cpp", dst / "a.cpp", fs::copy_options::overwrite_existing);
  writeDatabase(true, "-semgraph-invalid-option");
  p = index();
  require(p.failed == 1 && p.skipped == 1 && q.stats().units == 2,
          "failed changed compile command retained");
  writeDatabase();
  require(index().skipped == 2, "successful command recovered");
  {
    std::ofstream flags(dst / "flags.rsp");
    flags << "-DSEMGRAPH_FLAG";
  }
  writeDatabase(true, "@flags.rsp");
  p = index();
  require(p.failed == 0 && p.skipped == 1, "response file expanded");
  require(q.search({"conditionalFunction"}).size() == 1, "response file defines symbol");
  {
    std::ofstream flags(dst / "flags.rsp");
    flags << "-DSEMGRAPH_OTHER_FLAG";
  }
  p = index();
  require(p.failed == 0 && p.skipped == 1, "response file edit invalidates TU");
  require(q.search({"conditionalFunction"}).empty(), "response file stale symbol removed");
  writeDatabase();
  std::ofstream hdr(dst / "common.hpp", std::ios::app);
  hdr << "\nnamespace demo { struct Added {}; }\n";
  hdr.close();
  p = index();
  require(p.failed == 0 && p.skipped == 0, "header invalidation");
  require(q.search({"demo::Added"}).size() == 1, "new symbol");
  auto boxes = q.search({"demo::Box"});
  require(boxes.size() >= 3, "class template and specializations");
  {
    Storage reopened(dbPath);
    Query persisted(reopened);
    require(persisted.stats().symbols == q.stats().symbols, "persistent symbol catalog");
    require(persisted.search({"demo::Added"}).size() == 1, "persistent FTS catalog");
  }
  writeDatabase(false);
  p = index();
  require(p.skipped == 1 && q.stats().units == 1, "removed TU");
  require(q.search({"main", "function"}).empty(), "removed symbol");
  require(q.search({"demo::Base", "struct"}).size() == 1, "shared symbol retained");
  std::cout << "symbols " << q.stats().symbols << " edges " << q.stats().edges << "\n";
}
