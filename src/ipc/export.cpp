#include "semgraph/ipc.hpp"
#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_os_ostream.h>
#include <ostream>
namespace semgraph {
void exportJson(const Query &q, std::ostream &out) {
  llvm::raw_os_ostream stream(out);
  llvm::json::OStream json(stream, 2);
  q.readSnapshot([&] {
    json.object([&] {
      json.attribute("version", 1);
      json.attributeArray("symbols", [&] {
        q.visitSymbols([&](const Symbol &s) {
          json.value(llvm::json::Object{{"id", s.id},
                                        {"name", s.name},
                                        {"kind", s.kind},
                                        {"type", s.type},
                                        {"file", s.position.file},
                                        {"line", s.position.line},
                                        {"column", s.position.column},
                                        {"definition", s.definition}});
        });
      });
      json.attributeArray("edges", [&] {
        q.visitEdges([&](const Edge &e) {
          llvm::json::Value args(nullptr);
          if (!e.arguments.empty()) {
            auto parsed = llvm::json::parse(e.arguments);
            if (parsed)
              args = std::move(*parsed);
            else {
              llvm::consumeError(parsed.takeError());
              args = e.arguments;
            }
          }
          json.value(llvm::json::Object{{"from", e.from},
                                        {"to", e.to},
                                        {"kind", e.kind},
                                        {"file", e.position.file},
                                        {"line", e.position.line},
                                        {"column", e.position.column},
                                        {"context", e.context},
                                        {"type", e.type},
                                        {"arguments", std::move(args)},
                                        {"potential", e.potential}});
        });
      });
    });
  });
  stream << '\n';
}
} // namespace semgraph
