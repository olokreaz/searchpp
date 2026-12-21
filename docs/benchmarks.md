# Benchmarks

Run from the repository root:

```sh
tests/benchmark.sh build 100 4
```

The script generates a CMake project with a shared header, virtual methods, templates and independent translation units. It uses a fresh SQLite database for cold indexing, indexes it again without modifications, appends a declaration to the shared header and reindexes all dependent commands. The CLI reports wall time and Linux `getrusage(RUSAGE_SELF).ru_maxrss`. The query benchmark runs ten adjacency iterations over up to 1000 symbols and 100 FTS name lookups.

Measured locally with Clang/LLVM 23.1.5, SQLite 3.54.1 and a Release build, 100 TUs, four indexing workers.

| Workload | Wall time | Peak RSS |
|---|---:|---:|
| Cold index | 0.895 s | 64.5 MiB |
| Unchanged index | 0.007 s | 34.5 MiB |
| Shared-header edit | 0.981 s | 64.3 MiB |
| 5290 adjacency queries | 0.392 s | 34.7 MiB (query process) |
| 100 FTS lookups | 0.014 s | same process |

The cold index held 528 canonical symbols and 3548 unique relations. The shared-header edit added one symbol and one relation. SQLite size was about 7 MiB.

## Self-index

The indexer was also run on its own CMake compilation database, which includes Clang/LLVM and FTXUI headers.

```sh
build/semgraph build/self.sqlite index build/compile_commands.json 2
build/semgraph build/self.sqlite stats
build/semgraph build/self.sqlite tui
```

Eight TUs produced 2609 canonical symbols and 17538 unique relationships. With two workers the cold index took 26.768 seconds and peaked at approximately 947 MiB RSS. The unchanged reindex skipped all eight TUs in 0.159 seconds at approximately 35.5 MiB RSS. SQLite integrity checking succeeded and all recorded edge endpoints resolved to symbols.

The synthetic workload and self-index illustrate the impact of compilation complexity. Their measurements reflect this particular machine, compiler, dependency set and worker count.
