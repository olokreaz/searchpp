# cpp-semgraph

Standalone C++26 semantic indexer for C++ projects using Clang LibTooling, LLVM, SQLite and FTXUI. It builds a persistent graph from every compilation command, including declarations, definitions, calls, references, types, inheritance, macros, includes and data-access relationships.

## Build

Required tools and libraries:

- Clang/LLVM 23.1 with development headers and CMake packages, LLD.
- CMake 3.27+, Ninja.
- SQLite 3.38+ with FTS5 and the trigram tokenizer.
- Conan 2 for FTXUI 6.1.9.

```sh
export CONAN_HOME="$PWD/.deps/conan"
CC=clang CXX=clang++ conan profile detect --force
CC=clang CXX=clang++ conan install . -of build-conan \
  -s compiler=clang -s compiler.version=23 -s compiler.libcxx=libstdc++11 \
  -s compiler.cppstd=26 -c tools.cmake.cmaketoolchain:generator=Ninja --build=missing
cmake -S . -B build -G Ninja -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/build-conan/build/Release/generators/conan_toolchain.cmake"
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

If Conan is provided through uv, replace `conan` with `uvx --from conan conan`. To build the CLI/core with no FTXUI dependency, use a separate build directory, `-DSEMGRAPH_TUI=OFF` and omit the Conan toolchain. The build targets the installed LLVM/Clang 23.1 API. CMake locates Clang builtin headers using the compiler resource directory. Override it with `-DSEMGRAPH_CLANG_RESOURCE_DIR=/path/to/clang/resource-dir` if needed.

## Index a project

Generate a compilation database using the project's own build configuration (for CMake, `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`). The included fixture is also a buildable C++ project.

```sh
cmake -S tests/fixture -B build/sample -G Ninja -DCMAKE_CXX_COMPILER=clang++
cmake --build build/sample
build/semgraph project.sqlite index build/sample/compile_commands.json 4
build/semgraph project.sqlite stats
build/semgraph project.sqlite search demo
build/semgraph project.sqlite search compute instance-method
build/semgraph project.sqlite tui
build/semgraph project.sqlite export > graph.json
```

Use the same database when running `index` again after edits. Expanded compiler commands and SHA-256 fingerprints of the main file and transitively loaded headers determine which translation units need rebuilding. Removed commands are deleted from the index. On a failed compilation the last successfully committed contributions for that source file are retained, and the command exits nonzero. The progress log includes warnings/errors from Clang and the final elapsed time, memory and graph statistics.

The search command prints the symbol identifier in its first column. Use it in subsequent queries (quote it in your shell).

```sh
build/semgraph project.sqlite edges 'SYMBOL_ID' in Calls
build/semgraph project.sqlite edges 'SYMBOL_ID' in Writes
build/semgraph project.sqlite edges 'SYMBOL_ID' in Initializes
build/semgraph project.sqlite calls 'FUNCTION_ID' in 0 42 constant
build/semgraph project.sqlite walk 'CLASS_ID' in 4 Inherits
build/semgraph project.sqlite path 'FROM_ID' 'TO_ID' 8 Calls
```

The `calls` command matches a zero-based argument index by evaluated constant, exact source text or static type. `edges` also accepts an optional substring filter on argument metadata. Queries filtered by `Calls` expand potential virtual targets across the recorded override hierarchy.

Identifiers derive from Clang USRs. Locals and internal-linkage symbols are qualified with location/TU information where necessary. Parameters are identified by their owning function and ordinal.

## Interactive interface

Run `build/semgraph project.sqlite tui`.

- Search by name and optional exact kind or file substring.
- Select a symbol and inspect physical locations, types and relationship occurrences.
- Filter the relationship tree by kind (for example `Calls`, `Inherits`, `Writes`).
- Tab changes focus, arrows select, Space expands a relation, Enter navigates to its symbol.
- F2 cycles incoming/outgoing/both, F3 returns to the previous symbol, F4 loads more results, F5 refreshes the database and source preview.
- Page Up/Down scrolls the source, Esc exits.

## C++ query API

Link the CMake target `query`. The graph model lives in `include/semgraph/graph.hpp`.

```cpp
semgraph::Storage db("project.sqlite");
semgraph::Query query(db);
auto symbols = query.search({"compute", "instance-method"});
if (!symbols.empty()) {
    auto filter = semgraph::EdgeFilter::forRelation(semgraph::RelationKind::Calls);
    auto callers = query.edges(symbols.front().id, semgraph::Direction::Incoming, filter);
    auto hierarchy = query.walk(symbols.front().id, semgraph::Direction::Incoming, 5, filter);
}
```

Use `EdgeFilter::Argument` for exact argument filtering and `potential` to select exact or potential edges.

## Testing and benchmarks

```sh
ctest --test-dir build --output-on-failure
tests/benchmark.sh build 100 4
build/semgraph project.sqlite bench
```

The benchmark creates a separate generated workload under the build directory, measures cold and incremental indexing (including a shared-header edit), and runs timed adjacency and FTS queries. Results and scope are documented in [docs/benchmarks.md](docs/benchmarks.md).

## Architecture

See [PLAN](PLAN.md), [clangd research](docs/clangd.md), and [architecture and limits](docs/architecture.md).
