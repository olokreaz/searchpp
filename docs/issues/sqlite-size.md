# Open issue — SQLite index reached 30 GB on a large project

Schema 2 implements edge interning, binary call and flow metadata, compact ownership and an explicit schema 1 migration. See [measured results](../storage-design.md). The reported 30 GB project remains unmeasured.

One user reported an approximately 30 GB database. Its TU count, ValueFlow coverage and size breakdown are unknown. Measure these before attributing the growth to a particular feature.

On a separate self-index snapshot with 48,709 edges, the unique index on graph_edges occupied 46.9 MiB, the rows occupied 29.9 MiB and the database had 33.7 MiB of free pages. The unique key repeats textual endpoints, file paths, context, type and arguments. These measurements predate the source-position indexes.

## Read-only diagnostics

Run against an existing index. The dbstat virtual table requires SQLite compiled with SQLITE_ENABLE_DBSTAT_VTAB. Scanning large indexes may take time. Record the size of the WAL separately if present.

```sh
sqlite3 -readonly project.sqlite <<'SQL'
SELECT name, round(sum(pgsize)/1048576.0,2) AS MiB
FROM dbstat GROUP BY name ORDER BY sum(pgsize) DESC;
SELECT round(page_size*freelist_count/1048576.0,2) AS free_MiB
FROM pragma_page_size, pragma_freelist_count;
SELECT count(*) AS translation_units FROM units;
SELECT kind, count(*) AS edges, sum(length(CAST(args AS BLOB))) AS argument_bytes
FROM graph_edges GROUP BY kind ORDER BY edges DESC;
SQL
```

## Work to evaluate

- Compare compact integer keys for USRs, paths, types and TU ownership. Preserve external IDs and exact edge identity.
- Measure shared header contributions and repeated argument metadata. Evaluate interning and separate metadata storage.
- Evaluate optional ValueFlow and dependency scope controls separately. These affect graph coverage.
- Compare cold and incremental indexing time, peak RSS, query latency, database and WAL sizes. Verify equivalent queries, exports, source positions and call contexts after changes and TU removal.
- Document schema compatibility, migration or rebuild steps and peak disk requirements.

[Design proposal and layout measurements](../storage-design.md)
