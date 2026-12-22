#pragma once
#include "semgraph/graph.hpp"
#include <sqlite3.h>
#include <string_view>
namespace semgraph {
class Statement {
  sqlite3_stmt *stmt_{};

public:
  Statement(sqlite3 *, std::string_view);
  ~Statement();
  Statement(const Statement &) = delete;
  void bind(int, std::string_view);
  void bind(int, long long);
  void bindBlob(int, std::string_view);
  bool step();
  void reset();
  std::string str(int) const;
  long long integer(int) const;
};
class Storage {
  sqlite3 *db_{};
  bool compact_{};
  void removeParts(const std::string &);
  void refreshGraph();

public:
  enum class Mode { Update, ReadOnly };
  explicit Storage(const std::string &path, Mode mode = Mode::Update);
  ~Storage();
  Storage(const Storage &) = delete;
  sqlite3 *db() const {
    return db_;
  }
  void exec(std::string_view);
  void replace(const Unit &);
  void erase(const std::string &);
  std::vector<UnitRecord> units() const;
  std::vector<Dependency> dependencies(const std::string &) const;
  bool current(const std::string &, const std::string &) const;
  void saveRun(const IndexRun &);
  Stats stats() const;
};
std::string digestFile(const std::string &);
std::string digestBytes(std::string_view);
} // namespace semgraph
