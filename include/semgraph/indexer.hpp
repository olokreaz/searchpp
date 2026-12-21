#pragma once
#include "semgraph/storage.hpp"
#include <functional>
namespace semgraph {
struct Progress : IndexRun {
  std::string file;
  std::string diagnostics;
};
Progress indexProject(Storage &, const std::string &compilationDatabase, unsigned jobs,
                      const std::function<void(const Progress &)> & = {});
} // namespace semgraph
