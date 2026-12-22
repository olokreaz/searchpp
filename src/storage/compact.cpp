#include "compact.hpp"
#include "semgraph/payload.hpp"
#include <stdexcept>
namespace semgraph {
void createCompact(Storage &db) {
  db.exec(R"SQL(
CREATE TABLE edge_strings(id INTEGER PRIMARY KEY,value TEXT NOT NULL UNIQUE,refs INTEGER NOT NULL DEFAULT 0);
CREATE TABLE facts(
  id INTEGER PRIMARY KEY,src INTEGER NOT NULL,dst INTEGER NOT NULL,kind INTEGER NOT NULL,
  file INTEGER NOT NULL,line INTEGER NOT NULL,col INTEGER NOT NULL,context INTEGER NOT NULL,
  type INTEGER NOT NULL,args BLOB NOT NULL,potential INTEGER NOT NULL,
  UNIQUE(src,dst,kind,file,line,col,context,type,args,potential));
CREATE INDEX fact_dst ON facts(dst,kind);
CREATE INDEX fact_src ON facts(src,kind);
CREATE INDEX fact_occ ON facts(file,line,col,kind,dst);
CREATE TABLE unit_keys(id INTEGER PRIMARY KEY,unit TEXT NOT NULL UNIQUE REFERENCES units ON DELETE CASCADE);
CREATE TRIGGER unit_key AFTER INSERT ON units BEGIN
  INSERT INTO unit_keys(unit) VALUES(new.id);
END;
CREATE TABLE owners(unit INTEGER REFERENCES unit_keys ON DELETE CASCADE,
 edge INTEGER REFERENCES facts ON DELETE CASCADE,PRIMARY KEY(unit,edge)) WITHOUT ROWID;
CREATE INDEX owners_reverse ON owners(edge);
CREATE VIEW unit_edges AS SELECT k.unit,o.edge FROM owners o JOIN unit_keys k ON o.unit=k.id;
CREATE VIEW graph_edges AS
 SELECT e.id,s.value src,d.value dst,k.value kind,f.value file,e.line,e.col,
        c.value context,t.value type,e.args,e.potential
 FROM facts e JOIN edge_strings s ON e.src=s.id JOIN edge_strings d ON e.dst=d.id
 JOIN edge_strings k ON e.kind=k.id JOIN edge_strings f ON e.file=f.id
 JOIN edge_strings c ON e.context=c.id JOIN edge_strings t ON e.type=t.id;
-- Count each distinct string once per edge, even when context equals src.
CREATE TRIGGER fact_insert AFTER INSERT ON facts BEGIN
 UPDATE edge_strings SET refs=refs+1 WHERE id IN (new.src,new.dst,new.kind,new.file,new.context,new.type);
END;
CREATE TRIGGER fact_delete AFTER DELETE ON facts BEGIN
 UPDATE edge_strings SET refs=refs-1 WHERE id IN (old.src,old.dst,old.kind,old.file,old.context,old.type);
 DELETE FROM edge_strings WHERE refs=0 AND id IN (old.src,old.dst,old.kind,old.file,old.context,old.type);
END;
PRAGMA user_version=2;
)SQL");
}
void setupPayloadFunctions(sqlite3 *db) {
  auto decode = [](sqlite3_context *ctx, int, sqlite3_value **argv) {
    try {
      auto *p = static_cast<const char *>(sqlite3_value_blob(argv[0]));
      auto n = sqlite3_value_bytes(argv[0]);
      auto result = payload::json({p ? p : "", static_cast<size_t>(n)});
      sqlite3_result_text64(ctx, result.data(), result.size(), SQLITE_TRANSIENT, SQLITE_UTF8);
    } catch (const std::exception &e) {
      sqlite3_result_error(ctx, e.what(), -1);
    }
  };
  if (sqlite3_create_function(db, "edge_json", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, nullptr,
                              decode, nullptr, nullptr) != SQLITE_OK)
    throw std::runtime_error(sqlite3_errmsg(db));
  Statement(
      db,
      "CREATE TEMP VIEW graph_relations AS SELECT "
      "src,dst,kind,file,line,col,context,type,edge_json(args) AS args,potential FROM graph_edges")
      .step();
}
CompactWriter::CompactWriter(sqlite3 *db)
    : insertKey(db, "INSERT OR IGNORE INTO edge_strings(value) VALUES(?)"),
      lookupKey(db, "SELECT id FROM edge_strings WHERE value=?"),
      insertEdge(
          db, "INSERT OR IGNORE INTO facts VALUES(nullif(?11,0),?1,?2,?3,?4,?5,?6,?7,?8,?9,?10)"),
      lookupEdge(db, "SELECT id FROM facts WHERE src=? AND dst=? AND kind=? AND file=? AND line=? "
                     "AND col=? AND context=? AND type=? AND args=? AND potential=?"),
      link(db, "INSERT OR IGNORE INTO owners VALUES((SELECT id FROM unit_keys WHERE unit=?),?)") {}
long long CompactWriter::intern(const std::string &key) {
  if (auto it = keys.find(key); it != keys.end())
    return it->second;
  lookupKey.bind(1, key);
  if (!lookupKey.step()) {
    lookupKey.reset();
    insertKey.bind(1, key);
    insertKey.step();
    insertKey.reset();
    lookupKey.bind(1, key);
    if (!lookupKey.step())
      throw std::runtime_error("String interning failed");
  }
  auto id = lookupKey.integer(0);
  lookupKey.reset();
  if (keys.size() >= 32768)
    keys.clear();
  keys.emplace(key, id);
  return id;
}
void CompactWriter::write(const Edge &e, std::string_view unit, long long originalId) {
  std::string converted;
  std::string_view args = e.arguments;
  if (args.starts_with("[") || args.starts_with("{")) {
    converted = payload::pack(args);
    args = converted;
  }
  long long fields[] = {intern(e.from),          intern(e.to),    intern(e.kind),
                        intern(e.position.file), e.position.line, e.position.column,
                        intern(e.context),       intern(e.type)};
  auto bind = [&](Statement &s) {
    for (int i = 0; i < 8; i++)
      s.bind(i + 1, fields[i]);
    s.bindBlob(9, args);
    s.bind(10, e.potential);
  };
  bind(insertEdge);
  insertEdge.bind(11, originalId);
  insertEdge.step();
  insertEdge.reset();
  if (originalId)
    return;
  bind(lookupEdge);
  if (!lookupEdge.step())
    throw std::runtime_error("Edge insertion failed");
  link.bind(1, unit);
  link.bind(2, lookupEdge.integer(0));
  link.step();
  link.reset();
  lookupEdge.reset();
}
} // namespace semgraph
