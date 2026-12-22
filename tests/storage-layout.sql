-- sqlite3 -readonly index.sqlite < tests/storage-layout.sql
-- Scratch space proportional to the edge set. Run on a representative small sample.
.bail on
.headers on
.mode column
PRAGMA temp_store=FILE;
PRAGMA temp.cache_size=-32768;
BEGIN;
-- Repack both layouts in the same order, with the same lookup paths.
CREATE TEMP TABLE baseline(
 id INTEGER PRIMARY KEY, src TEXT, dst TEXT, kind TEXT, file TEXT,
 line INTEGER, col INTEGER, context TEXT, type TEXT, args TEXT, potential INTEGER,
 UNIQUE(src,dst,kind,file,line,col,context,type,args,potential));
INSERT INTO baseline SELECT * FROM graph_edges ORDER BY id;
CREATE INDEX temp.baseline_src ON baseline(src,kind);
CREATE INDEX temp.baseline_dst ON baseline(dst,kind);
CREATE INDEX temp.baseline_occ ON baseline(file,line,col,kind,dst);
CREATE TEMP TABLE baseline_owner(unit TEXT,edge INTEGER,PRIMARY KEY(unit,edge));
INSERT INTO baseline_owner SELECT unit,edge FROM unit_edges ORDER BY rowid;
CREATE INDEX temp.baseline_reverse ON baseline_owner(edge);

-- Charge the full dictionary (including reverse lookup) to the compact layout.
-- Keep JSON byte-for-byte identical to isolate the effect of replacing keys.
CREATE TEMP TABLE dict(id INTEGER PRIMARY KEY, value TEXT NOT NULL UNIQUE);
INSERT INTO dict(value)
 SELECT src FROM baseline UNION SELECT dst FROM baseline UNION SELECT kind FROM baseline
 UNION SELECT file FROM baseline UNION SELECT context FROM baseline
 UNION SELECT type FROM baseline UNION SELECT unit FROM baseline_owner;
CREATE TEMP TABLE slim(
 id INTEGER PRIMARY KEY, src INTEGER NOT NULL, dst INTEGER NOT NULL, kind INTEGER NOT NULL,
 file INTEGER NOT NULL, line INTEGER, col INTEGER, context INTEGER NOT NULL,
 type INTEGER NOT NULL, args TEXT, potential INTEGER,
 UNIQUE(src,dst,kind,file,line,col,context,type,args,potential));
INSERT INTO slim
 SELECT b.id,s.id,d.id,k.id,f.id,b.line,b.col,c.id,t.id,b.args,b.potential
 FROM baseline b JOIN dict s ON s.value=b.src JOIN dict d ON d.value=b.dst
 JOIN dict k ON k.value=b.kind JOIN dict f ON f.value=b.file
 JOIN dict c ON c.value=b.context JOIN dict t ON t.value=b.type ORDER BY b.id;
CREATE INDEX temp.slim_src ON slim(src,kind);
CREATE INDEX temp.slim_dst ON slim(dst,kind);
CREATE INDEX temp.slim_occ ON slim(file,line,col,kind,dst);
CREATE TEMP TABLE slim_owner(unit INTEGER,edge INTEGER,PRIMARY KEY(unit,edge)) WITHOUT ROWID;
INSERT INTO slim_owner SELECT d.id,b.edge FROM baseline_owner b JOIN dict d ON d.value=b.unit
 ORDER BY d.id,b.edge;
CREATE INDEX temp.slim_reverse ON slim_owner(edge);

-- A failed round trip aborts before reporting sizes.
CREATE TEMP TABLE verified(ok INTEGER CHECK(ok=1));
INSERT INTO verified SELECT
 (SELECT count(*) FROM baseline)=(SELECT count(*) FROM slim)
 AND (SELECT count(*) FROM baseline_owner)=(SELECT count(*) FROM slim_owner)
 AND NOT EXISTS(
 SELECT id,src,dst,kind,file,line,col,context,type,args,potential FROM baseline
 EXCEPT
 SELECT b.id,s.value,d.value,k.value,f.value,b.line,b.col,c.value,t.value,b.args,b.potential
 FROM slim b JOIN dict s ON s.id=b.src JOIN dict d ON d.id=b.dst
 JOIN dict k ON k.id=b.kind JOIN dict f ON f.id=b.file
 JOIN dict c ON c.id=b.context JOIN dict t ON t.id=b.type)
 AND NOT EXISTS(SELECT unit,edge FROM baseline_owner EXCEPT
 SELECT d.value,b.edge FROM slim_owner b JOIN dict d ON d.id=b.unit);
SELECT (SELECT count(*) FROM slim) AS edges,(SELECT count(*) FROM slim_owner) AS owners,
 (SELECT count(*) FROM dict) AS strings;
WITH pages AS (
 SELECT CASE WHEN name LIKE '%baseline%' THEN 'baseline'
             WHEN name LIKE '%dict%' THEN 'dictionary'
             WHEN name LIKE '%slim%' THEN 'compact' END AS layout, pgsize
 FROM dbstat('temp')
)
SELECT layout,sum(pgsize)/1024 AS KiB FROM pages WHERE layout IS NOT NULL GROUP BY layout;
ROLLBACK;
