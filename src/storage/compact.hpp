#pragma once
#include "semgraph/storage.hpp"
#include <unordered_map>
namespace semgraph {
void createCompact(Storage &db);
void setupPayloadFunctions(sqlite3 *db);
class CompactWriter {
  Statement insertKey, lookupKey, insertEdge, lookupEdge, link;
  std::unordered_map<std::string, long long> keys;
  long long intern(const std::string &key);

public:
  explicit CompactWriter(sqlite3 *db);
  void write(const Edge &edge, std::string_view unit, long long originalId = 0);
};
} // namespace semgraph
