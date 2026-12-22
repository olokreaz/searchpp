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

## Upgrade an existing index without Clang

New databases use schema 2. Schema 1 remains readable and writable in its original format. To get compact storage, stop writers and choose an unused output path. The destination directory must support hard links and have room for the second database, journal and temporary files. SQLite may create WAL sidecars when reading a WAL database.

```sh
sqlite3 -readonly project.sqlite 'PRAGMA user_version'
# Run migrate only if the result is 1.
build/semgraph project.sqlite migrate project-v2.sqlite
build/semgraph project-v2.sqlite stats
build/semgraph project-v2.sqlite tui
```

Migration opens the input read-only, copies one snapshot, checks decoded edges, TU ownership, counts, foreign keys and integrity, then publishes the new file without overwriting existing files. Keep the original for rollback. Use the new path for subsequent commands, including incremental indexing with the original compilation database. Migration does not read the C++ sources or run Clang. It preserves existing data and cannot recover facts absent from an older extractor.

The copy is a single operation. After a hard interruption, check for abandoned `.semgraph-migrate-*` directories beside the destination before retrying. There is no resume support. An ordinary failure cleans up staging. See [storage and verification](docs/storage-design.md).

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

## CLI query cookbook

Run the fixture commands in [Index a project](#index-a-project) first. Define this helper once in the same shell. Change the database path to query another project.

```sh
sg() { build/semgraph project.sqlite "$@"; }
```

### 1. Find a symbol

Use `sg query symbols 'NAME kind:KIND type:TYPE scope:OWNER file:PATH limit:N'`. Every field is optional. Start with a name fragment and narrow the results. The output columns are ID, Kind, Name, Type and Location.

```sh
sg query symbols 'compute'
sg query symbols 'compute kind:instance-method file:a.cpp type:int'
sg query symbols 'name:demo::A::a kind:field type:int'
sg query symbols 'name:a kind:parameter scope:demo::fooAPtr type:"unsigned int"'
sg query symbols 'kind:field scope:demo::A'
sg query symbols 'name:demo::overloaded kind:function type:"int (int)"'
sg query symbols 'kind:struct-template'
sg query symbols 'kind:struct-specialization'
sg query symbols 'kind:file b.cpp'
sg query symbols 'kind:flow-field-write file:b.cpp'
sg query symbols 'transform flow:true limit:10'
```

| Symbol filter | Meaning |
|---|---|
| Bare text or `name:` | Case-insensitive name substring. Multiple words form one phrase. |
| `kind:` | Exact kind. `parameter` aliases `param`. |
| `type:` | Case-sensitive substring of the printed Clang type or signature. Copy spelling from the Type column. |
| `scope:` | Case-sensitive name substring of a direct owner linked by Contains. |
| `file:` | Case-sensitive path substring at the symbol's canonical location. |
| `flow:true` | Include synthetic expression nodes alongside ordinary symbols. Default false. An explicit flow kind also enables that kind. |
| `limit:` | Maximum rows, default 100. Zero removes the limit. |

Quote the whole expression with single quotes in a POSIX shell and use double quotes inside for values containing spaces. In the TUI use the expression directly after pressing `/` in the corresponding pane.

### 2. Discover kinds and type spellings

Clang supplies symbol kinds. Common values include `namespace`, `class`, `struct`, `union`, `enum`, `function`, `instance-method`, `static-method`, `constructor`, `destructor`, `field`, `variable`, `param`, `type`, `type-alias`, `template-type-param`, `file` and `macro`. Template kinds can carry `-template`, `-specialization` or `-partial-specialization`. A `struct` filter excludes `struct-template`.

Value-flow kinds are `flow-address`, `flow-call-result`, `flow-cast`, `flow-constant`, `flow-construction`, `flow-expression`, `flow-field-read`, `flow-field-write`, `flow-memory-read`, `flow-memory-write`, `flow-operation` and `flow-return`.

For the exact vocabulary in your database, these optional SQLite CLI queries list kinds, method signatures and stored relation names. Replace `instance-method` with any kind from the first query.

```sh
sqlite3 -readonly project.sqlite 'SELECT kind,count(*) FROM symbol_catalog GROUP BY kind ORDER BY kind'
sqlite3 -readonly project.sqlite "SELECT DISTINCT type FROM symbol_catalog WHERE kind='instance-method' ORDER BY type LIMIT 30"
sqlite3 -readonly project.sqlite 'SELECT DISTINCT kind FROM graph_edges ORDER BY kind'
```

### 3. Query one hop around a symbol

Use `sg query relations 'of:ANCHOR RELATION dir:in|out|both'`. Only `of:` is required. Supply an exact, unique Name or an ID from step 1. For example, `Writes` points from the writer to the field. Ask for incoming writes at the field or outgoing writes at the writer.

```sh
sg query relations 'of:demo::A::a Writes dir:in'
sg query relations 'of:demo::fooAPtr Writes dir:out target-kind:field target-type:int'
sg query relations 'of:demo::A::a Reads dir:in target:GetA'
sg query relations 'of:demo::A::a Initializes dir:in'
sg query relations 'of:demo::fooAPtr Contains dir:out target-kind:parameter'
sg query relations 'of:demo::Base Inherits dir:in'
sg query relations 'of:demo::Derived::compute Overrides dir:out'
sg query relations 'of:demo::Derived::compute Calls dir:in certainty:potential'
sg query relations 'of:main Calls dir:out target:invoke context:main file:b.cpp arg-text:0=d arg:1=7'
sg query relations 'of:main Calls dir:out arg:0=42 arg-type:0=int target-kind:function'
sg query relations 'of:demo::A::a ValueFlow dir:both limit:10'
```

| Relation filter | Meaning |
|---|---|
| Bare relation or `relation:` | One relation, case-insensitive. Omit for all kinds. Argument filters imply Calls if omitted. |
| `dir:` | `in` finds sources, `out` finds destinations. Default `both`. |
| `target:`, `target-type:`, `target-kind:` | Filter the opposite endpoint. Name and type use case-sensitive substrings, kind uses exact matching. |
| `context:`, `file:` | Case-sensitive substring of the enclosing context name or the path where the relation occurs. |
| `certainty:` | `exact`, `potential` or `any` (default). Exact describes static evidence, not execution frequency. |
| `arg:0=42` | Evaluated constant at zero-based index 0. |
| `arg-text:0=d`, `arg-type:0=int` | Exact source text or static type at that index. Repeat argument filters to require all matches. |
| `limit:` | Maximum rows per direction. Default 0 means unlimited in the CLI. |

Different filters combine with AND. Repeating a single-valued field such as kind replaces its previous value. Run separate queries for alternatives.

| Relation | Stored direction from source to destination |
|---|---|
| Calls | Caller → callee. Filtering by Calls includes possible virtual targets. |
| References | Referencing context → referenced symbol |
| Reads / Writes / Initializes | Reading, writing or initializing context → affected symbol |
| Inherits | Derived class → base class |
| Overrides | Overriding method → overridden method |
| Constructs | Constructing context → constructor |
| Instantiates | Instantiation → template |
| UsesType | User → type |
| Contains | Owner → member, parameter or other contained symbol |
| Includes | Including file → included file |
| PassesArgument | Calling context → formal parameter |
| ValueFlow | Value source → next value destination |

### 4. Resolve overloads and traverse multiple hops

An ambiguous anchor reports candidate IDs and signatures. The following shell example selects the integer overload by its exact printed name and type. Keep IDs quoted because they may contain shell metacharacters.

```sh
overload=$(sg query symbols 'demo::overloaded kind:function' | awk -F '\t' '$3=="demo::overloaded" && $4=="int (int)" {print $1}')
sg query relations "of:$overload Calls dir:in"
sg edges "$overload" in Calls
sg calls "$overload" in 0 42 constant
base=$(sg query symbols 'demo::Base kind:struct' | awk -F '\t' '$3=="demo::Base" {print $1}')
sg walk "$base" in 4 Inherits
sg path main demo::invoke 8 Calls
sg flow demo::A::a both 10 text 100
param=$(sg query symbols 'kind:parameter scope:demo::fooAPtr type:"unsigned int"' | awk -F '\t' '$3=="a" {print $1}')
sg flow "$param" out 10 text 100
```

`edges`, `calls` and `walk` take IDs. `path` and `flow` also resolve unique names. Use the exact relation capitalization in positional commands. Walk prints depth and ID, path prints the IDs along a directed route, and flow extracts a contextual graph. For a parameter named `a`, filter by scope first and pass its ID to flow.

For large databases see [Open issue on SQLite index size and read-only diagnostics](docs/issues/sqlite-size.md).

## IPC backend

Use `build/semgraph project.sqlite serve` to connect an independent client. See the [JSON-RPC contract, limits and examples](docs/ipc.md). The server opens an existing database read-only.

## Neovim

This repository doubles as a native Lua plugin (Neovim 0.11+, tested on 0.12.6). Build the executable once. The editor uses [read-only IPC over stdio](docs/ipc.md). The editor and CLI can share an existing database. No TUI, LSP, Lua dependencies or network service are needed. The standalone CLI still works without Neovim.

### Try it without changing your editor configuration

From this repository after building and running CTest with Neovim installed, open the field write in the sample project.

```sh
nvim --clean --cmd 'set runtimepath^=.' tests/fixture/b.cpp \
  -c 'lua require("searchpp").setup({root=vim.fn.getcwd(),db="build/tests/migration/compact.db"})' \
  -c 'normal! 6G8|' -c SearchppFlow
```

For a regular project, put the repository on runtimepath in init.lua or install it as a local plugin. These mappings are optional. The plugin registers commands only.

```lua
vim.opt.runtimepath:prepend(vim.fn.expand("~/develop/git/cpp-semgraph"))
require("searchpp").setup({
  db = "project.sqlite", -- use project-v2.sqlite if that is your migrated copy
  compile_commands = "build/compile_commands.json",
  jobs = 2,
  -- root = "/absolute/project/root",
  -- cmd = "/absolute/path/to/semgraph",
})
vim.keymap.set("n", "<leader>ss", "<cmd>Searchpp<cr>", { desc = "Symbol relations" })
vim.keymap.set("n", "<leader>sv", "<cmd>SearchppFlow<cr>", { desc = "Value flow" })
vim.keymap.set("n", "<leader>sf", "<cmd>SearchppFind<cr>", { desc = "Find symbols" })
```

By default the plugin searches upwards from the source buffer for project.sqlite, then .git, then falls back to the working directory. Set root explicitly for other layouts. Relative database and compilation paths resolve against that root. The executable defaults to the plugin's build/semgraph, then semgraph on PATH.

| Command | Action |
|---|---|
| `:SearchppIndex` | Run incremental indexing asynchronously. Requires an existing compilation database. |
| `:Searchpp` | Inspect the symbol under the cursor. Choose a candidate if several match. |
| `:Searchpp demo::fooAPtr` | Inspect a unique qualified name or ID. |
| `:SearchppFind kind:parameter scope:demo::fooAPtr` | Search using CLI symbol filters. |
| `:SearchppFlow` or `:SearchppFlow demo::A::a` | Browse the contextual value-flow graph. |
| `:SearchppStats` | Show TU, symbol and edge counts. |
| `:SearchppStop` | Close the explorer and its query process. Independent indexing jobs continue. |

Use j/k to select a result. The preview follows the selection. Enter or l explores it. Use h or Ctrl-O for history, o for the source occurrence, gd for the declaration, Ctrl-Q for quickfix, L for more results, ? for help and q to close. Tab switches to the source preview. Navigate the preview with Vim motions and press Enter or v on another identifier. Tab returns to the list.

Press / for a live filter in the current pane, for example `Writes dir:in` in relations. Press f for symbol search from any pane. Use Ctrl-N/P to select a match while typing, Enter to accept and Esc to cancel. Use r for relations and v for flow.

The flow view expands three levels initially. Arrows point along value transfer, dotted lines denote potential transfers, and ↩ refers to a vertex already shown. Space folds branches. Enter focuses a contextual vertex, 0 returns to the graph root, d cycles direction and +/- changes query depth. The preview moves below the list on narrow screens. Indexed locations refer to the last indexed files. Save changes and run :SearchppIndex to refresh them.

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

Trace values through assignments, field reads and writes, casts, computed expressions, arguments and function returns. If the index predates ValueFlow extraction, run index once to collect the missing facts. To inspect an existing flow graph, use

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
