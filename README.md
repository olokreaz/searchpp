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

## Named query filters

Use the same filter expressions in the CLI and the TUI. The CLI has two explicit contexts, symbols and relations. Values containing spaces can be quoted inside the expression.

```sh
build/semgraph project.sqlite query symbols 'compute kind:instance-method file:a.cpp type:int'
build/semgraph project.sqlite query symbols 'kind:parameter scope:demo::invoke'
build/semgraph project.sqlite query symbols 'kind:field type:int'
build/semgraph project.sqlite query relations 'of:demo::Derived::compute Calls dir:in certainty:potential'
build/semgraph project.sqlite query relations 'of:main Calls dir:out arg:0=42 arg-type:0=int target-kind:function'
```

Symbol filters combine a name substring, `kind:`, `file:`, `type:`, `scope:` (direct containing symbol) and `limit:`. Relation filters combine the relation kind, `of:` (anchor symbol), `dir:in|out|both`, `certainty:exact|potential|any`, `target:`, `target-kind:`, `target-type:`, `context:`, `file:`, `limit:` and zero-based arguments `arg:INDEX=VALUE`, `arg-text:INDEX=TEXT`, `arg-type:INDEX=TYPE`. Repeated argument filters are combined with AND. Target filters apply to the other endpoint relative to the anchor; context filters match the enclosing semantic context. Names with overloads require a symbol ID; the CLI lists matching IDs for ambiguous anchors.

## Interactive interface

Run `build/semgraph project.sqlite tui`. The dark Catppuccin Mocha palette distinguishes symbol kinds, exact/potential relations and the focused pane.

| Key | Action |
|---|---|
| `/` | Search the focused symbol or relation pane. Enter applies, Esc cancels, Up recalls the previous query. |
| `j/k`, arrows, `n/N` | Select next/previous result. |
| `gg/G`, Ctrl+D/U | First/last result, page down/up. |
| `h/l`, Tab | Change pane, collapse/expand relation tree or navigate its parent/child. |
| Enter, Space | Follow relation, toggle expansion. |
| Ctrl+O | Return to previous symbol. |
| `o/O` | Open source occurrence or symbol declaration in VISUAL, EDITOR, or vi. Vim/Neovim, Nano, Emacs and Code receive the source position. |
| `v`, `f` | Open the interactive value-flow graph or toggle the flow tree. |
| `p` | Open the current source location in a full-screen cursor view. |
| `d`, `r`, `+` | Change relation direction, refresh, load more results. |
| `?`, F1, `q` | Help, quit. |

The focused pane gets 68% of the available width. Tab switches panes. Long names are clipped within each pane.

To browse an indexed file, search for `kind:file b.cpp` and press `p`. Click a token or move with `hjkl`, `w/b`, `0/$`, `gg/G` and Ctrl+D/U. Tabs display as four spaces. The footer identifies the declaration or reference at the cursor by file, line and byte column. Tab cycles candidates. Enter opens relations and `v` opens value flow for that symbol. Esc returns from the graph to the source cursor. Use `o` to edit at the cursor. Reindex after edits to keep positions accurate.

The active relation anchor and direction are shown above the relationship tree. Search with `/` in that pane to filter its relationships using the same expression as the CLI; `of:` is optional there.

## Value-flow graphs

Trace values through assignments, field reads and writes, casts, computed expressions, arguments and function returns. Reindex after upgrading the indexer, then use:

```sh
build/semgraph project.sqlite flow 'demo::A::a' both 10 dot > a-flow.dot
dot -Tsvg a-flow.dot -o a-flow.svg
```

Select a field such as `demo::A::a` with `/` and press `v` to draw the graph directly in the terminal. The selected node stays centered. Use `h/l` to follow an incoming/outgoing edge and `j/k` to visit nodes in column order. Press Space to isolate incident edges when lines overlap. The footer lists neighbors by ID. A hollow arrow means at least one highlighted transfer at that endpoint is potential. The neighbor list marks individual potential transfers with `~`.

The graph shows source for the selected node on the right, or below the graph on narrower terminals. The highlighted character marks the indexed position. Press `p` to toggle the preview. Very short terminals hide the lower panel automatically.

Use `0` to return to the root, `d` to cycle both/in/out and `+/-` to change depth (1–32). Rebuilding resets selection to the root. The view requests up to 120 contextual nodes and displays LIMIT when truncated. Press `o` for the editor, Enter to inspect the node in the browser or Esc to return unchanged. Graph mode uses ValueFlow independently of tree filters.

The DOT export shows the actual graph with source positions and potential edges. See [value-flow model and examples](docs/value-flow.md).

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
