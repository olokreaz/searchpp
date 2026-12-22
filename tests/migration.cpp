#include "semgraph/indexer.hpp"
#include "semgraph/ipc.hpp"
#include "semgraph/migrate.hpp"
#include "semgraph/payload.hpp"
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace semgraph;
static void check(bool ok, const char *why) {
  if (!ok)
    throw std::runtime_error(why);
}
static std::string dump(Storage &db) {
  std::ostringstream stream;
  exportJson(Query(db), stream);
  return stream.str();
}
static long long scalar(Storage &db, const char *sql) {
  Statement s(db.db(), sql);
  check(s.step(), "no result");
  return s.integer(0);
}
int main(int argc, char **argv) {
  check(argc == 3, "fixture and working directory");
  fs::path src = argv[1], dir = argv[2];
  fs::create_directories(dir);
  auto original = (dir / "old #?%.db").string(), output = (dir / "compact.db").string();
  for (const auto &path : {original, output})
    for (auto suffix : {"", "-wal", "-shm", "-journal"})
      fs::remove(path + suffix);
  auto commands = (dir / "compile_commands.json").string();
  {
    std::ofstream file(commands);
    file << "[";
    for (auto name : {"a.cpp", "b.cpp"}) {
      if (std::string_view(name) == "b.cpp")
        file << ",";
      file << "{\"directory\":" << std::quoted(src.string()) << ",\"file\":" << std::quoted(name)
           << ",\"arguments\":[\"clang++\",\"-std=c++26\",\"-c\"," << std::quoted(name) << "]}";
    }
    file << "]";
  }
  sqlite3 *seed{};
  check(sqlite3_open(original.c_str(), &seed) == SQLITE_OK, "legacy seed");
  check(sqlite3_exec(seed, "PRAGMA user_version=1", nullptr, nullptr, nullptr) == SQLITE_OK,
        "legacy version");
  sqlite3_close(seed);
  std::string before;
  {
    Storage old(original);
    auto run = indexProject(old, commands, 2);
    check(run.failed == 0 && run.done == 2, "legacy indexing");
    before = dump(old);
  }
  auto digest = digestFile(original);
  migrateIndex(original, output);
  check(digestFile(original) == digest, "migration changed input");
  bool refused = false;
  try {
    migrateIndex(original, output);
  } catch (const std::exception &) {
    refused = true;
  }
  check(refused, "overwrote destination");
  {
    Storage db(output);
    check(scalar(db, "PRAGMA user_version") == 2, "schema");
    check(dump(db) == before, "export differs");
    check(scalar(db, "SELECT count(*) FROM facts WHERE typeof(args)!='blob' OR substr(args,1,1) IN "
                     "(x'5b',x'7b')") == 0,
          "JSON persisted");
    check(scalar(db, "SELECT count(*) FROM facts WHERE substr(args,1,1)=x'02'") > 0, "flow absent");
    auto run = indexProject(db, commands, 2);
    check(run.skipped == 2 && run.failed == 0, "migration forced extraction");
    for (auto &u : db.units())
      db.erase(u.id);
    check(db.stats().edges == 0 && scalar(db, "SELECT count(*) FROM edge_strings") == 0,
          "unowned data");
    check(indexProject(db, commands, 2).failed == 0 && dump(db) == before, "fresh v2 mismatch");
  }
  auto bytes = payload::calls();
  payload::append(bytes, std::string(400, 'x'), "char *", std::string_view("a\0b", 3));
  payload::append(bytes, "empty", "char *", "");
  payload::append(bytes, "unknown", "int", std::nullopt);
  check(payload::pack(payload::json(bytes)) == bytes, "binary metadata round trip");
  bool invalid = false;
  try {
    payload::json(bytes.substr(0, bytes.size() - 1));
  } catch (const std::exception &) {
    invalid = true;
  }
  check(invalid, "accepted truncated payload");
  bool failed = false;
  fs::path rejected = dir / "rejected.db";
  try {
    migrateIndex(output, rejected.string());
  } catch (const std::exception &) {
    failed = true;
  }
  check(failed && !fs::exists(rejected), "published invalid migration");
}
