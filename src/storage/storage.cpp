#include "semgraph/storage.hpp"
#include "compact.hpp"
#include "semgraph/payload.hpp"
#include <fstream>
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/SHA256.h>
#include <stdexcept>
namespace semgraph {
namespace {
void check(int rc, sqlite3 *db) {
  if (rc != SQLITE_OK)
    throw std::runtime_error(sqlite3_errmsg(db));
}
void bindEdge(Statement &statement, const Edge &edge, int at = 1) {
  statement.bind(at++, edge.from);
  statement.bind(at++, edge.to);
  statement.bind(at++, edge.kind);
  statement.bind(at++, edge.position.file);
  statement.bind(at++, edge.position.line);
  statement.bind(at++, edge.position.column);
  statement.bind(at++, edge.context);
  statement.bind(at++, edge.type);
  statement.bind(at++, payload::json(edge.arguments));
  statement.bind(at, edge.potential);
}
} // namespace
Statement::Statement(sqlite3 *db, std::string_view sql) {
  check(sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &stmt_, nullptr), db);
}
Statement::~Statement() {
  sqlite3_finalize(stmt_);
}
void Statement::bind(int i, std::string_view s) {
  check(sqlite3_bind_text(stmt_, i, s.empty() ? "" : s.data(), static_cast<int>(s.size()),
                          SQLITE_TRANSIENT),
        sqlite3_db_handle(stmt_));
}
void Statement::bindBlob(int i, std::string_view s) {
  check(sqlite3_bind_blob64(stmt_, i, s.empty() ? "" : s.data(), s.size(), SQLITE_TRANSIENT),
        sqlite3_db_handle(stmt_));
}
void Statement::bind(int i, long long n) {
  check(sqlite3_bind_int64(stmt_, i, n), sqlite3_db_handle(stmt_));
}
bool Statement::step() {
  int rc = sqlite3_step(stmt_);
  if (rc == SQLITE_ROW)
    return true;
  if (rc == SQLITE_DONE)
    return false;
  check(rc, sqlite3_db_handle(stmt_));
  return false;
}
void Statement::reset() {
  check(sqlite3_reset(stmt_), sqlite3_db_handle(stmt_));
  sqlite3_clear_bindings(stmt_);
}
std::string Statement::str(int i) const {
  auto p = sqlite3_column_text(stmt_, i);
  return p ? std::string(reinterpret_cast<const char *>(p), sqlite3_column_bytes(stmt_, i)) : "";
}
long long Statement::integer(int i) const {
  return sqlite3_column_int64(stmt_, i);
}
Storage::Storage(const std::string &path, Mode mode) {
  bool reader = mode == Mode::ReadOnly;
  if (sqlite3_open_v2((path.starts_with("file:") ? "./" + path : path).c_str(), &db_,
                      (reader ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE) |
                          SQLITE_OPEN_URI,
                      nullptr) != SQLITE_OK) {
    std::string error = sqlite3_errmsg(db_);
    sqlite3_close(db_);
    throw std::runtime_error(error);
  }
  try {
    sqlite3_busy_timeout(db_, 30000);
    int schemaVersion;
    {
      Statement version(db_, "PRAGMA user_version");
      version.step();
      schemaVersion = static_cast<int>(version.integer(0));
    }
    if (schemaVersion > 2)
      throw std::runtime_error("Index schema is newer than this executable");
    if (reader) {
      if (schemaVersion < 1)
        throw std::runtime_error("Expected a semgraph index, schema 1 or 2");
      compact_ = schemaVersion == 2;
      if (compact_)
        setupPayloadFunctions(db_);
      exec("PRAGMA query_only=ON");
      // Fail at startup if a different SQLite application uses the same user_version.
      Statement(db_,
                "SELECT id,name,kind,type,file,line,col,definition FROM symbol_catalog LIMIT 0");
      Statement(db_, "SELECT src,dst,kind,file,line,col,context,type,args,potential FROM "
                     "graph_relations LIMIT 0");
      Statement(db_, "SELECT unit,path,digest FROM dependencies LIMIT 0");
      return;
    }
    Statement existing(db_, "SELECT count(*) FROM sqlite_master WHERE type='table'");
    existing.step();
    compact_ = schemaVersion == 2 || (schemaVersion == 0 && existing.integer(0) == 0);
    existing.reset();
    exec("PRAGMA journal_mode=WAL; PRAGMA foreign_keys=ON; BEGIN;");
    exec(R"SQL(
CREATE TABLE IF NOT EXISTS units(id TEXT PRIMARY KEY, file TEXT, command TEXT);
CREATE TABLE IF NOT EXISTS index_run(singleton INTEGER PRIMARY KEY CHECK(singleton=1),total INT,done INT,skipped INT,failed INT,duration_ms INT,peak_rss_kib INT);
CREATE TABLE IF NOT EXISTS dependencies(unit TEXT REFERENCES units ON DELETE CASCADE, path TEXT, digest TEXT, PRIMARY KEY(unit,path));
CREATE TABLE IF NOT EXISTS symbol_parts(unit TEXT REFERENCES units ON DELETE CASCADE,id TEXT,name TEXT,kind TEXT,type TEXT,file TEXT,line INT,col INT,definition INT,PRIMARY KEY(unit,id,file,line,col,definition));
CREATE INDEX IF NOT EXISTS symbol_canonical ON symbol_parts(id,definition DESC,file,line,col,unit);
CREATE INDEX IF NOT EXISTS symbol_occurrence ON symbol_parts(file,line,col,id);
)SQL");
    if (compact_) {
      if (schemaVersion == 0)
        createCompact(*this);
      setupPayloadFunctions(db_);
    } else
      exec(R"SQL(
CREATE TABLE IF NOT EXISTS graph_edges(
  id INTEGER PRIMARY KEY,
  src TEXT NOT NULL,dst TEXT NOT NULL,kind TEXT NOT NULL,file TEXT NOT NULL,
  line INT NOT NULL,col INT NOT NULL,context TEXT NOT NULL,type TEXT NOT NULL,args TEXT NOT NULL,potential INT NOT NULL,
  UNIQUE(src,dst,kind,file,line,col,context,type,args,potential)
);
CREATE INDEX IF NOT EXISTS graph_edge_src ON graph_edges(src,kind);
CREATE INDEX IF NOT EXISTS graph_edge_dst ON graph_edges(dst,kind);
CREATE INDEX IF NOT EXISTS graph_occurrence ON graph_edges(file,line,col,kind,dst);
CREATE TABLE IF NOT EXISTS unit_edges(
  unit TEXT REFERENCES units ON DELETE CASCADE,edge INTEGER REFERENCES graph_edges ON DELETE CASCADE,
  PRIMARY KEY(unit,edge)
);
CREATE INDEX IF NOT EXISTS unit_edges_edge ON unit_edges(edge);
CREATE VIEW IF NOT EXISTS graph_relations AS SELECT src,dst,kind,file,line,col,context,type,args,potential FROM graph_edges;
)SQL");
    exec(R"SQL(
CREATE VIEW IF NOT EXISTS symbols AS SELECT id,name,kind,type,file,line,col,definition FROM
(SELECT *,row_number() OVER(PARTITION BY id ORDER BY definition DESC,file,line,col,unit) AS rn FROM symbol_parts) WHERE rn=1;
CREATE TABLE IF NOT EXISTS symbol_catalog(id TEXT UNIQUE NOT NULL,name TEXT,kind TEXT,type TEXT,file TEXT,line INT,col INT,definition INT);
CREATE INDEX IF NOT EXISTS catalog_kind ON symbol_catalog(kind);
CREATE INDEX IF NOT EXISTS catalog_name ON symbol_catalog(name);
CREATE VIRTUAL TABLE IF NOT EXISTS symbol_search USING fts5(name,content='symbol_catalog',content_rowid='rowid',tokenize='trigram');
CREATE TRIGGER IF NOT EXISTS catalog_insert AFTER INSERT ON symbol_catalog BEGIN
  INSERT INTO symbol_search(rowid,name) VALUES(new.rowid,new.name);
END;
CREATE TRIGGER IF NOT EXISTS catalog_delete AFTER DELETE ON symbol_catalog BEGIN
  INSERT INTO symbol_search(symbol_search,rowid,name) VALUES('delete',old.rowid,old.name);
END;
CREATE TRIGGER IF NOT EXISTS catalog_update AFTER UPDATE OF name ON symbol_catalog WHEN old.name IS NOT new.name BEGIN
  INSERT INTO symbol_search(symbol_search,rowid,name) VALUES('delete',old.rowid,old.name);
  INSERT INTO symbol_search(rowid,name) VALUES(new.rowid,new.name);
END;
CREATE TEMP TABLE affected_symbols(id TEXT PRIMARY KEY);
CREATE TEMP TABLE affected_edges(id INTEGER PRIMARY KEY);
)SQL");
    if (schemaVersion == 0 && !compact_) {
      exec("INSERT INTO symbol_catalog SELECT * FROM symbols WHERE NOT EXISTS(SELECT 1 FROM "
           "symbol_catalog)");
      Statement legacy(db_, "SELECT 1 FROM sqlite_master WHERE type='table' AND name='edge_parts'");
      if (legacy.step()) {
        exec(R"SQL(

INSERT OR IGNORE INTO graph_edges(src,dst,kind,file,line,col,context,type,args,potential)
SELECT src,dst,kind,file,line,col,context,type,args,potential FROM edge_parts;
INSERT OR IGNORE INTO unit_edges
SELECT p.unit,g.id FROM edge_parts p JOIN graph_edges g
USING(src,dst,kind,file,line,col,context,type,args,potential);
PRAGMA user_version=1;

)SQL");
      } else
        exec("PRAGMA user_version=1");
    }
    exec("COMMIT");
  } catch (...) {
    sqlite3_close(db_);
    throw;
  }
}
Storage::~Storage() {
  sqlite3_close(db_);
}
void Storage::exec(std::string_view sql) {
  check(sqlite3_exec(db_, std::string(sql).c_str(), nullptr, nullptr, nullptr), db_);
}
void Storage::removeParts(const std::string &id) {
  Statement affected(
      db_, "INSERT OR IGNORE INTO affected_symbols SELECT id FROM symbol_parts WHERE unit=?");
  affected.bind(1, id);
  affected.step();
  Statement affectedEdges(
      db_, "INSERT OR IGNORE INTO affected_edges SELECT edge FROM unit_edges WHERE unit=?");
  affectedEdges.bind(1, id);
  affectedEdges.step();
  Statement s(db_, "DELETE FROM units WHERE id=?");
  s.bind(1, id);
  s.step();
}
void Storage::refreshGraph() {
  exec(R"SQL(
DELETE FROM symbol_catalog WHERE id IN (
  SELECT a.id FROM affected_symbols a WHERE NOT EXISTS(SELECT 1 FROM symbol_parts p WHERE p.id=a.id)
);
INSERT INTO symbol_catalog
SELECT p.id,p.name,p.kind,p.type,p.file,p.line,p.col,p.definition
FROM affected_symbols a JOIN symbol_parts p ON p.rowid=(
  SELECT q.rowid FROM symbol_parts q WHERE q.id=a.id ORDER BY definition DESC,file,line,col,unit LIMIT 1
) WHERE true
ON CONFLICT(id) DO UPDATE SET
  name=excluded.name,kind=excluded.kind,type=excluded.type,file=excluded.file,
  line=excluded.line,col=excluded.col,definition=excluded.definition
WHERE symbol_catalog.name IS NOT excluded.name OR symbol_catalog.kind IS NOT excluded.kind
   OR symbol_catalog.type IS NOT excluded.type OR symbol_catalog.file IS NOT excluded.file
   OR symbol_catalog.line IS NOT excluded.line OR symbol_catalog.col IS NOT excluded.col
   OR symbol_catalog.definition IS NOT excluded.definition;
DELETE FROM affected_symbols;
)SQL");
  exec(compact_ ? R"SQL(
DELETE FROM facts WHERE id IN (
  SELECT a.id FROM affected_edges a WHERE NOT EXISTS(SELECT 1 FROM owners u WHERE u.edge=a.id)
);
DELETE FROM affected_edges;
)SQL"
                : R"SQL(
DELETE FROM graph_edges WHERE id IN (
  SELECT a.id FROM affected_edges a WHERE NOT EXISTS(SELECT 1 FROM unit_edges u WHERE u.edge=a.id)
);
DELETE FROM affected_edges;
)SQL");
}
void Storage::erase(const std::string &id) {
  exec("BEGIN IMMEDIATE");
  try {
    removeParts(id);
    refreshGraph();
    exec("COMMIT");
  } catch (...) {
    exec("ROLLBACK");
    throw;
  }
}
void Storage::replace(const Unit &u) {
  exec("BEGIN IMMEDIATE");
  try {
    removeParts(u.id);
    Statement tu(db_, "INSERT INTO units VALUES(?,?,?)");
    tu.bind(1, u.id);
    tu.bind(2, u.file);
    tu.bind(3, u.command);
    tu.step();
    Statement dep(db_, "INSERT OR REPLACE INTO dependencies VALUES(?,?,?)");
    for (auto &d : u.dependencies) {
      dep.bind(1, u.id);
      dep.bind(2, d.path);
      dep.bind(3, d.digest);
      dep.step();
      dep.reset();
    }
    Statement sym(db_, "INSERT OR REPLACE INTO symbol_parts VALUES(?,?,?,?,?,?,?,?,?)");
    for (auto &s : u.symbols) {
      sym.bind(1, u.id);
      sym.bind(2, s.id);
      sym.bind(3, s.name);
      sym.bind(4, s.kind);
      sym.bind(5, s.type);
      sym.bind(6, s.position.file);
      sym.bind(7, s.position.line);
      sym.bind(8, s.position.column);
      sym.bind(9, s.definition);
      sym.step();
      sym.reset();
    }
    Statement affected(
        db_, "INSERT OR IGNORE INTO affected_symbols SELECT id FROM symbol_parts WHERE unit=?");
    affected.bind(1, u.id);
    affected.step();
    if (compact_) {
      CompactWriter writer(db_);
      for (const auto &edge : u.edges)
        writer.write(edge, u.id);
    } else {
      Statement e(db_, "INSERT OR IGNORE INTO "
                       "graph_edges(src,dst,kind,file,line,col,context,type,args,potential) "
                       "VALUES(?,?,?,?,?,?,?,?,?,?)");
      Statement link(db_, R"SQL(
INSERT OR IGNORE INTO unit_edges
SELECT ?,id FROM graph_edges WHERE src=? AND dst=? AND kind=? AND file=? AND line=? AND col=?
  AND context=? AND type=? AND args=? AND potential=?
)SQL");
      for (auto &r : u.edges) {
        bindEdge(e, r);
        e.step();
        e.reset();
        link.bind(1, u.id);
        bindEdge(link, r, 2);
        link.step();
        link.reset();
      }
    }
    refreshGraph();
    exec("COMMIT");
  } catch (...) {
    exec("ROLLBACK");
    throw;
  }
}
std::vector<UnitRecord> Storage::units() const {
  Statement s(db_, "SELECT id,file FROM units");
  std::vector<UnitRecord> out;
  while (s.step())
    out.push_back({s.str(0), s.str(1)});
  return out;
}
std::vector<Dependency> Storage::dependencies(const std::string &id) const {
  Statement s(db_, "SELECT path,digest FROM dependencies WHERE unit=?");
  s.bind(1, id);
  std::vector<Dependency> out;
  while (s.step())
    out.push_back({s.str(0), s.str(1)});
  return out;
}
bool Storage::current(const std::string &id, const std::string &command) const {
  Statement s(db_, "SELECT 1 FROM units WHERE id=? AND command=?");
  s.bind(1, id);
  s.bind(2, command);
  return s.step();
}
Stats Storage::stats() const {
  Statement s(db_, std::string("SELECT (SELECT count(*) FROM units),(SELECT count(*) FROM "
                               "symbol_catalog),(SELECT count(*) FROM ") +
                       (compact_ ? "facts)" : "graph_edges)"));
  s.step();
  Stats result{s.integer(0), s.integer(1), s.integer(2)};
  Statement last(
      db_,
      "SELECT total,done,skipped,failed,duration_ms,peak_rss_kib FROM index_run WHERE singleton=1");
  if (last.step())
    result.lastRun =
        IndexRun{size_t(last.integer(0)), size_t(last.integer(1)), size_t(last.integer(2)),
                 size_t(last.integer(3)), last.integer(4),         last.integer(5)};
  return result;
}
void Storage::saveRun(const IndexRun &run) {
  Statement s(db_, "INSERT OR REPLACE INTO index_run VALUES(1,?,?,?,?,?,?)");
  s.bind(1, run.total);
  s.bind(2, run.done);
  s.bind(3, run.skipped);
  s.bind(4, run.failed);
  s.bind(5, run.durationMs);
  s.bind(6, run.peakRssKiB);
  s.step();
}
std::string digestFile(const std::string &file) {
  std::ifstream in(file, std::ios::binary);
  if (!in)
    return "missing";
  llvm::SHA256 hash;
  char buf[16384];
  while (in.read(buf, sizeof buf) || in.gcount())
    hash.update(llvm::StringRef(buf, in.gcount()));
  return llvm::toHex(hash.final());
}
std::string digestBytes(std::string_view bytes) {
  llvm::SHA256 hash;
  hash.update(llvm::StringRef(bytes));
  return llvm::toHex(hash.final());
}
} // namespace semgraph
