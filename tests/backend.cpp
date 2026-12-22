#include "semgraph/ipc.hpp"
#include <filesystem>
#include <sstream>
#include <stdexcept>
using namespace semgraph;
static void check(bool ok, const char *reason) {
  if (!ok)
    throw std::runtime_error(reason);
}
static std::string exchangeFrames(const Query &q, const std::string &frames) {
  std::istringstream input(frames);
  std::ostringstream output;
  serve(q, input, output);
  return output.str();
}
int main(int argc, char **argv) {
  check(argc == 2, "expected test db path");
  std::string path = argv[1];
  std::filesystem::remove(path);
  Storage writer(path);
  Unit unit{"test", "a.cpp", "cmd"};
  Position pos{"a.cpp", 1, 2};
  unit.symbols = {{"caller", "caller", "function", "void()", pos},
                  {"field", "a", "field", "int", pos},
                  {"other", "aaa", "field", "long", pos}};
  unit.edges = {{"caller", "other", "Writes", pos, "caller", "long"},
                {"caller", "field", "Writes", {"a.cpp", 2, 4}, "caller", "int"}};
  writer.replace(unit);
  Storage reader(path, Storage::Mode::ReadOnly);
  Query q(reader);
  check(sqlite3_db_readonly(reader.db(), "main") == 1, "writer privileges");
  auto reply = exchangeFrames(
      q,
      R"({"jsonrpc":"2.0","id":0,"method":"relations","params":{"symbol":"caller","query":"Writes dir:out context:caller target-type:int target-kind:field limit:1"}}
{"jsonrpc":"2.0","id":"back","method":"relations","params":{"symbol":"a","query":"Writes dir:in target:call"}}
)");
  check(reply.contains("\"target\":") && reply.contains("\"direction\":\"out\"") &&
            reply.contains("\"direction\":\"in\"") && !reply.contains("aaa"),
        "filtered adjacency");
  check(q.named("a", 2).size() == 1, "name substring collision");
  const std::string lookup =
      R"({"jsonrpc":"2.0","id":4,"method":"symbol","params":{"symbol":"field"}})";
  q.readSnapshot([&] {
    check(q.symbol("field")->name == "a", "initial snapshot");
    unit.symbols[1].name = "changed";
    unit.edges.clear();
    writer.replace(unit);
    check(exchangeFrames(q, lookup).contains("\"name\":\"a\""), "reader saw partial update");
    check(q.edges("caller", Direction::Outgoing).size() == 2, "snapshot lost edges");
  });
  check(exchangeFrames(q, lookup).contains("\"name\":\"changed\""), "stale response");
  check(q.edges("caller", Direction::Outgoing).empty(), "stale statement cache");
  auto bad = std::string(1024 * 1024 + 1, 'x') + "\n" + std::string(48, '[') + "\n";
  bad += R"({"jsonrpc":"2.0","method":"stats"}
{"jsonrpc":"2.0","id":2,"method":"flow","params":{"symbol":"caller","depth":-2}}
{"jsonrpc":"2.0","id":3,"method":"capabilities"}
)";
  std::istringstream results(exchangeFrames(q, bad + lookup));
  std::string line;
  for (auto token : {"-32600", "-32600", "-32602", "maxRequestBytes", "changed"})
    check(bool(std::getline(results, line)) && line.contains(token),
          "framing or notification error");
  check(!std::getline(results, line), "extra notification reply");
  writer.erase("test");
  check(exchangeFrames(q, lookup).contains("-32602"), "removed symbol still returned");
}
