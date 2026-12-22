# Compact storage and incremental analysis

## Implemented in schema 2

New databases use numeric edge keys and compact TU ownership. Schema 1 remains supported. Use the [explicit copy migration](../README.md#upgrade-an-existing-index-without-clang) to upgrade. This is the first storage phase. The later scheduling, fact coverage, inference and alternative engine sections describe future work.

- `facts` stores edge coordinates, flags, interned keys and a binary payload. `edge_strings` maps stable text to local integers. Insert and delete triggers count distinct key references once per fact and remove unreferenced keys. IDs are private and may be reused. `owners` is a WITHOUT ROWID table linking `unit_keys` to facts. Symbols, command records, FTS and dependency digests keep their existing representations.
- The collector writes argument arrays and flow records directly to length-prefixed binary fields using LLVM ULEB128. Tag 1 encodes repeated text/type pairs and an optional constant with a presence byte. Tag 2 encodes operation, expression, detail, call site and call context. Empty arguments and decimal parameter ordinals retain their spelling. Compilation command JSON remains part of TU identity. Unknown legacy payloads that cannot round-trip exactly are retained verbatim.
- `graph_edges` is a SQL view with decoded names and binary args in schema 2. The application installs a temporary `graph_relations` view with the `edge_json` function. Use the CLI or Query API for decoded metadata. Direct SQL consumers of schema 1 JSON must adapt. Argument filters can decode candidate metadata during queries. Query instances cache two prepared adjacency statements. Export orders all fields to break ties between occurrences.
- Migration streams edge rows using a bounded dictionary cache and copies other tables inside SQLite. The input is attached with mode=ro. The staging database limits its main page count against free space at startup with a reserve of 10% capped at 512 MiB. This is not a forecast of the required size. Leave extra room for scratch, journals and concurrent disk use. The migration verifies every edge against the original ID, checks membership and counts, foreign keys and integrity, then closes the staged database and publishes by hard link. No checkpoint/resume yet.

### Whole-file check

On the historical self-index with 48,709 edges and 55,914 owner pairs, the original file occupied 159.7 MiB including 33.7 MiB of free pages. The new file occupied 37.7 MiB. The old snapshot predated the source-position indexes. A separate copy opened with the current schema 1 code used 138.2 MiB of live pages including those indexes. The original SHA-256 remained unchanged and JSON exports matched byte for byte. One local run of 10,000 adjacency queries returned 17,990 results in 0.168 s on the schema 1 copy and 0.178 s on schema 2. Query peak RSS was about 37 MiB on both. These measurements do not predict the size or latency of a different project.

## Decision and evidence

Keep SQLite as the transactional owner of facts, provenance and search. First change the representation of the data. Treat traversal accelerators and inferred relations as disposable products of those facts. The first release should work from one database file plus SQLite's own journal files.

Run the following on a small representative **schema 1** index with the SQLite CLI and dbstat. The script creates two temporary layouts and validates every decoded edge and ownership pair. Allow scratch disk for both layouts, sorting and verification. A long read transaction can also delay WAL checkpointing. Use an idle sample. Avoid running this experiment on the reported 30 GB database without a disk budget.

```sh
sqlite3 -readonly legacy.sqlite < tests/storage-layout.sql
```

| Local snapshot | Edges | TU–edge pairs | Text layout KiB | Integer layout KiB | Dictionary KiB | Total reduction |
|---|---:|---:|---:|---:|---:|---:|
| Fixture | 661 | 776 | 712 | 148 | 40 | 73.6% |
| Earlier self-index | 48,709 | 55,914 | 110,980 | 13,420 | 2,492 | 85.7% |

Both layouts include edge uniqueness, source, destination and occurrence indexes, forward ownership and reverse lookup. Both preserve argument JSON, coordinates, edge IDs and certainty. The compact layout interns repeated strings including TU IDs and uses a WITHOUT ROWID ownership table. Dictionary cost includes its unique index. The baseline rebuilds indexes even if the historical snapshot lacked the occurrence index. Results measure allocated pages in freshly populated tables. They exclude symbol tables, FTS, dependencies, WAL, free pages, build scratch, CPU and RAM. Query and incremental write costs remain open. See [the size issue](issues/sqlite-size.md) for whole-database diagnostics.

### When to reconsider the engine

| Candidate | Suitable use | Decision gate |
|---|---|---|
| SQLite with integer keys | Atomic TU updates, deletion, incoming/outgoing lookup, FTS and joins | Default while measured write throughput and p95 traversal meet project needs |
| Immutable CSR adjacency with a SQLite delta | Repeated large walks on a stable graph | Prototype only if profiling shows adjacency reads dominate after batching and compact keys. Include reverse adjacency, tombstones, merging and rebuild space in the comparison. |
| Ordered key/value store | High sustained ingestion with prefix scans | Compare if the serialized writer remains the bottleneck. Include secondary indexes, crash recovery, search consistency and compaction traffic. |
| Columnar snapshots | Offline whole-project analytics | Optional export if full scans dominate. Keep interactive edits transactional. |

Do not maintain a second permanent copy of the entire graph by default. A derived adjacency snapshot must carry its source generation. Readers fall back to SQL on gaps. Apply deletions before additions, publish snapshots atomically and retain the prior generation until existing readers finish.

## What triggers work

Today indexProject hashes the v4 revision, canonical path, working directory and expanded argv into the TU ID. It checks dependency contents once per unique path per run and still walks each TU's dependency list. A new revision changes every TU ID, including IDs embedded in local symbols. A two-TU fixture run measured the following Clang action counts.

| Run | Clang actions | Skipped |
|---|---:|---:|
| First run | 2 | 0 |
| Identical inputs | 0 | 2 |
| Append a comment to b.cpp | 1 | 1 |
| Append a comment to shared common.hpp | 2 | 0 |

A shared header can legitimately invalidate every TU. Even comments can move source positions. Never skip consumers solely because exported declarations look unchanged.

### Separate identities and versions

1. **Configuration identity** is the main path, working directory and ordered effective argv. Keep distinct configurations for one file. Preserve existing external IDs by retaining the v4 derivation as a stable legacy namespace for existing inputs. Freeze its prefix independently of future extractor revisions. Keep numeric row IDs private. Never silently reinterpret existing local IDs.
2. **Input snapshot** records the exact source buffers consumed, toolchain and resource identity, relevant environment, response file expansion and resolved include search inputs. Record missing probes such as __has_include and earlier candidate paths that could shadow an existing header. Where these cannot be tracked, mark the configuration for conservative validation. Recheck changed inputs before publishing a worker result.
3. **Storage schema** changes migrate existing records or rebuild secondary indexes from facts. No Clang execution for a lossless conversion.
4. **Fact coverage** is per TU and fact family, e.g. core occurrences, flow, cast evidence. Store producer version and complete, missing, stale or failed status. An empty complete family differs from missing data. If several required families need a parse, collect them in one frontend action. Avoid storing serialized ASTs per TU.
5. **Analysis rules and caches** have independent versions. Changes to wrapper rules, graph layout or query syntax consume existing facts. Request additional parsing only if required evidence was never recorded. Offer an explicit scoped backfill and report partial results until coverage is complete.

| Change | Proposed action |
|---|---|
| TUI, export, query planner | No extraction |
| New secondary index or FTS tokenizer | Rebuild affected structure from stored rows |
| Changed wrapper model | Invalidate dependent summaries and cached answers |
| New evidence such as cast source range | Backfill requested TUs missing that family, expand scope explicitly |
| Source or resolved header content | Reparse dependent configurations |
| Compiler, target, flags or search path | Revalidate affected configurations, conservatively reparse if uncertain |
| Removed command | Remove its ownership atomically, collect unowned facts |

### Schedule and publish

- Scan distinct dependencies once. For strict CLI runs compare content digests. A future watcher can supply candidates, with reconciliation after missed events. Timestamp and size alone cannot prove equality.
- Maintain reverse lookup by file and TU. Compare the current digest against **each owner's recorded digest**. A failed TU may still refer to the prior header while another has advanced. Track additions and removed commands separately.
- Plan a dry run listing affected TUs and reasons before expensive work. Distinguish files checked, frontend actions, summary updates and SQL writes in reports.
- Bound both worker count and queued bytes. Keep SQLite writes serialized. Discard results from superseded jobs. Commit each replacement and its superseded ownership together. Preserve previous successful contributions on failure and expose stale status. For multiple configurations with ambiguous successors, publish replacements for that source as a group.
- Increment the graph generation in the publishing transaction. Readers pin a consistent snapshot. Never combine inferred summaries from one generation with a different set of facts silently.

## Proposed logical tables

| Group | Stored once | Lookups |
|---|---|---|
| Configurations | Stable public key, command, main file, environment, state | Configuration key and main file |
| Files and dependencies | Interned path, digest per observed version, TU and include probes | Both TU → files and file → TUs |
| Symbols and occurrences | Stable USR, name, kind, type, declaration coordinates and definition flag | USR, canonical symbol, file/line/column, FTS |
| Edges | Numeric endpoints, kind, file, line, column, context, type, payload and certainty | Both endpoint/kind orders and source position |
| Ownership | Unique pairs of TU and fact for edges and occurrences | Composite primary key WITHOUT ROWID and reverse index |
| Coverage and summaries | Input revision, family version, status and summary dependencies | TU/family, changed fact and reverse dependents |

Use SQLite INTEGER keys with no 32-bit file or 16-bit column assumption. Stable public strings remain available for export, CLI IDs and overload selection. Resolve names in batches for result pages. Keep exact equality for deduplication including context, payload and potential flag. Use non-null sentinels for absent optional keys so unique constraints work. A digest may narrow candidates but cannot replace the equality check.

First migrate edges and ownership while retaining the existing payload and query semantics. Measure JSON separately. If justified, store typed call arguments by payload ID and ordinal, intern static types, retain exact constant spelling and index only measured access paths. Keep macro spelling and source text needed for offline queries. Only substitute source ranges when an exact backing content version is available. Preserve JSON at the IPC boundary.

Share facts after semantic comparison. Identical header bytes can produce different facts under different macros, include orders and instantiations. If ownership dominates, group identical complete fact sets into shared fragments and map TUs to fragments. Verify membership and visibility before merging. Never use a header path alone as a semantic key.

## Inferred relations without graph explosion

For Interface::foo(void-like data) → Impl::foo(p) → p.Get() → cast to A* → obj->a write, store the override, parameter ordinal, actual/formal binding, call result, cast and write occurrences. A wrapper summary must justify that Get exposes the receiver's storage. A matching method name alone is insufficient. Report the cast as observed and the inferred contract as potential, with the evidence chain and configuration.

Compute MayRepresent and MayWrite on demand. Retain the query's call-site pairing and intersect compatible ownership at each step. Cross-TU calls need a compatible build configuration and symbol binding, not one shared TU. Keep alternate implementations separate. Bound depth, states and output size, and surface truncation or missing evidence. Use a worklist for recursive summaries. Propagate changes to callers only when the exported summary changes. Cache bounded results keyed by configuration, rule version, query and input revisions. Invalidate negative answers on new matching facts or overrides too. Start with generation-wide cache invalidation for correctness.

## Original rollout goals and remaining acceptance criteria

1. Collect read-only size breakdowns, cold and warm runs, a single-source edit and a common-header edit. Record frontend count, wall time, peak RSS, WAL peak and p50/p95 point lookup, traversal and source navigation.
2. Add a storage adapter behind Query. Compare decoded rows, owner sets, canonical symbols, overload IDs, argument filters, graph contexts, paths and normalized exports against schema 1. Run identical workloads on both stores. Count SQL queries per traversal to catch decoding regressions.
3. Implement an explicit offline copy migration from a pinned, idle source. Preflight free space for destination, indexes, journal and scratch. Refuse insufficient space. Copy by key ranges with checkpoints bound to the source fingerprint. Reject resume after source changes. Validate foreign keys, integrity, row equality and ownership before publishing. Open the new path explicitly and keep the original available for rollback. Never auto-migrate a large database on TUI startup.
4. Test interruption, failed commands, dropped TUs, shared headers, new include candidates, multiple configurations and version-only upgrades. Require zero frontend actions for storage-only and rule-only changes when facts suffice. Measure full database size and update churn before choosing further complexity.
