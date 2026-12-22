#include "semgraph/migrate.hpp"
#include "compact.hpp"
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <system_error>

namespace semgraph {
namespace {
namespace fs = std::filesystem;
struct Staging {
  fs::path dir;
  explicit Staging(const fs::path &parent) {
    auto pattern = (parent / ".semgraph-migrate-XXXXXX").string();
    if (!mkdtemp(pattern.data()))
      throw std::system_error(errno, std::generic_category(), "Create staging directory");
    dir = pattern;
  }
  ~Staging() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};
std::string readOnlyUri(const fs::path &source) {
  std::string uri = "file:";
  for (unsigned char c : fs::canonical(source).string()) {
    if (c == '?' || c == '#' || c == '%') {
      constexpr char hex[] = "0123456789ABCDEF";
      uri += '%';
      uri += hex[c >> 4];
      uri += hex[c & 15];
    } else
      uri += c;
  }
  return uri + "?mode=ro";
}
void validate(Storage &db) {
  Statement edges(db.db(), R"SQL(
SELECT (SELECT count(*) FROM old.graph_edges) = count(*) FROM old.graph_edges a JOIN main.graph_edges b ON a.id=b.id
WHERE (a.src,a.dst,a.kind,a.file,a.line,a.col,a.context,a.type,a.args,a.potential)
 IS (b.src,b.dst,b.kind,b.file,b.line,b.col,b.context,b.type,edge_json(b.args),b.potential)
LIMIT 1
)SQL");
  Statement physical(
      db.db(), "SELECT (SELECT count(*) FROM old.graph_edges)=(SELECT count(*) FROM main.facts)");
  if (!physical.step() || !physical.integer(0) || !edges.step() || !edges.integer(0))
    throw std::runtime_error("Edge verification failed");
  Statement owners(db.db(), R"SQL(
SELECT 1 FROM old.unit_edges o WHERE NOT EXISTS(
 SELECT 1 FROM main.owners n WHERE n.edge=o.edge AND
 n.unit=(SELECT id FROM main.unit_keys WHERE unit=o.unit)) LIMIT 1
)SQL");
  if (owners.step())
    throw std::runtime_error("Ownership verification failed");
  for (std::string name :
       {"units", "dependencies", "index_run", "symbol_parts", "symbol_catalog", "unit_edges"}) {
    Statement counts(db.db(), "SELECT (SELECT count(*) FROM old." + name +
                                  ")=(SELECT count(*) FROM main." + name + ")");
    if (!counts.step() || !counts.integer(0))
      throw std::runtime_error("Row count mismatch: " + name);
  }
  Statement fk(db.db(), "PRAGMA main.foreign_key_check");
  if (fk.step())
    throw std::runtime_error("Foreign key verification failed");
  Statement integrity(db.db(), "PRAGMA main.integrity_check");
  if (!integrity.step() || integrity.str(0) != "ok")
    throw std::runtime_error("Integrity check failed");
}
void convert(const fs::path &source, const fs::path &staged) {
  Storage db(staged.string());
  db.exec("PRAGMA journal_mode=DELETE; PRAGMA temp_store=FILE; PRAGMA cache_size=-32768;");
  {
    Statement attach(db.db(), "ATTACH DATABASE ? AS old");
    attach.bind(1, readOnlyUri(source));
    attach.step();
    if (sqlite3_db_readonly(db.db(), "old") != 1)
      throw std::runtime_error("Source must be read only");
  }
  db.exec("BEGIN");
  {
    Statement version(db.db(), "PRAGMA old.user_version");
    if (!version.step() || version.integer(0) != 1)
      throw std::runtime_error("Migration expects a schema 1 index");
  }
  auto available = fs::space(staged.parent_path()).available;
  Statement page(db.db(), "PRAGMA main.page_size");
  if (!page.step())
    throw std::runtime_error("Missing page size");
  auto pageSize = page.integer(0);
  page.reset();
  // Leave headroom for the rollback journal and other processes.
  auto reserved = std::min<std::uintmax_t>(available / 10, 512ULL * 1024 * 1024);
  if ((available - reserved) / pageSize < 64)
    throw std::runtime_error("Insufficient migration space");
  db.exec("PRAGMA main.max_page_count=" + std::to_string((available - reserved) / pageSize));
  std::cerr << "Copying units, dependencies and symbols\n";
  db.exec(R"SQL(
INSERT INTO main.units SELECT * FROM old.units;
INSERT INTO main.index_run SELECT * FROM old.index_run;
INSERT INTO main.dependencies SELECT * FROM old.dependencies;
INSERT INTO main.symbol_parts SELECT * FROM old.symbol_parts;
INSERT INTO main.symbol_catalog SELECT * FROM old.symbol_catalog;
)SQL");
  {
    CompactWriter writer(db.db());
    Statement rows(db.db(), "SELECT id,src,dst,kind,file,line,col,context,type,args,potential FROM "
                            "old.graph_edges ORDER BY id");
    size_t count = 0;
    while (rows.step()) {
      Edge edge{rows.str(1), rows.str(2),
                rows.str(3), {rows.str(4), int(rows.integer(5)), int(rows.integer(6))},
                rows.str(7), rows.str(8),
                rows.str(9), bool(rows.integer(10))};
      writer.write(edge, {}, rows.integer(0));
      if (++count % 100000 == 0)
        std::cerr << count << " edges\n";
    }
  }
  db.exec("INSERT INTO main.owners SELECT k.id,o.edge FROM old.unit_edges o JOIN main.unit_keys k "
          "ON k.unit=o.unit");
  std::cerr << "Checking decoded edges, ownership and integrity\n";
  validate(db);
  db.exec("COMMIT; DETACH DATABASE old;");
}
} // namespace
void migrateIndex(const std::string &input, const std::string &output) {
  auto dst = fs::absolute(output);
  if (!fs::is_regular_file(input))
    throw std::runtime_error("Missing input database");
  if (fs::exists(dst) || fs::exists(output + "-wal") || fs::exists(output + "-shm") ||
      fs::exists(output + "-journal"))
    throw std::runtime_error("Choose a new output path");
  Staging stage(dst.parent_path());
  auto file = stage.dir / "index.sqlite";
  convert(input, file);
  // Same filesystem, atomic no-clobber publication after SQLite has closed.
  fs::create_hard_link(file, dst);
  std::cout << "Migrated to " << output << " (" << fs::file_size(dst) << " bytes)\n";
}
} // namespace semgraph
