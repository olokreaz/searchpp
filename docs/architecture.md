# Architecture

The core has independent CMake targets.

| Module | Responsibility |
|---|---|
| graph | Owning symbol, edge, position, dependency, indexing-run structures and relation-kind enum. |
| indexer | Compilation database, response-file expansion, independent ClangTool actions, private VFS per worker, Clang Index roles, AST enrichment and include callbacks. |
| storage | SQLite transactional persistence, per-command provenance, stable symbol catalog, unique graph edges, dependency fingerprints and indexing statistics. |
| query | Parameterized SQL, FTS5 trigram name search, directional indexed adjacency, breadth-first walk, shortest path and shared named filters for CLI and TUI. |
| tui | FTXUI components, filters, a hierarchical relationship browser, source excerpt, navigation history and indexing statistics. |
| ipc | Read-only JSON-RPC over stdio, streaming versioned JSON export and Graphviz DOT. |

Only the indexer adapter uses Clang AST/LibTooling APIs. The storage and export modules use LLVM Support for SHA-256 and JSON respectively. The public graph and query headers have no dependency on clangd or LSP. SQLite handles search and persisted adjacency; the traversal uses a visited set in C++ to bound work by the visited graph rather than enumerating every possible path in a recursive SQL query.

## Persistence

Each compilation database entry has a SHA-256 identity derived from the canonical main path, compilation directory, expanded command arguments and indexer revision. Different compiler configurations for the same file have separate contributions.

- `units` and `dependencies` track successful commands and transitively loaded files. The dependency fingerprints use the actual Clang source buffers when available.
- `symbol_parts` preserves per-TU declaration/definition provenance. A sorted covering index selects the best location (definition first) for every affected symbol ID. `symbol_catalog` materializes the deduplicated result and is maintained with an FTS5 trigram index.
- Schema 2 stores unique edges in `facts` and TU membership in `owners`. The `graph_edges` and `unit_edges` views expose textual keys. Schema 1 uses the original tables. See [compact storage](storage-design.md) for payload details.
- `index_run` records the most recent run's counts, duration and process peak RSS.

Replacing a contribution removes its old provenance, inserts its new records, refreshes the affected canonical symbols, and drops edges with no remaining owners in one SQLite transaction. Graph readers see committed data. Commands removed from the database are cleaned up. When a replacement command for the same source fails, its previous contribution is preserved until successful reindexing. There is one serialized SQLite writer in the parallel indexing process. Active workers release ASTs and their collected TU data after commit.

Indexing is driven explicitly by running the CLI again. This design supports later watch mode, daemon IPC, or a scheduler without changing the graph/query API.

## Semantics

| Relationship | Direction |
|---|---|
| Calls | Caller → direct, statically devirtualized, or potential callee |
| References, Reads, Writes | Enclosing context → referenced symbol |
| Inherits | Derived → base |
| Overrides | Overrider → overridden method |
| Constructs | Context → constructor |
| Instantiates | Specialization/instantiation → primary template |
| UsesType | Context/declaration → referenced named or canonical type |
| Contains | Container → member |
| Includes | Including file → included file |
| PassesArgument | Directly referenced argument symbol (otherwise calling context) → formal parameter |
| Initializes | Declaring context/constructor → variable or field |

Clang Index provides declaration, definition, reference, read/write, inheritance and override roles. The AST visitor adds call sites, template instantiations, construction, arguments and initialization relationships. Source positions are physical, one-based line and column with expansion locations for macro uses. At the query boundary call arguments are JSON arrays of the expression spelling, static type and evaluated integer, floating-point or ordinary string constant where possible. PassesArgument records the argument ordinal and calling context.

The index uses full Clang USRs, disambiguates location-qualified USRs by canonical file path, qualifies internal-linkage symbols by command, and merges parameter redeclarations by function and ordinal. Kind suffixes identify templates, partial specializations and specializations. Type nodes represent canonical Clang types. Macro identities use Clang macro USRs and physical definition paths.

Clang's devirtualization API resolves calls with known concrete object types. A dynamic call carries a potential link to the static method. Call queries can derive additional potential target edges through transitive overrides, including incoming call queries on overriding methods. A function-pointer call is linked to its pointer declaration or a synthetic unresolved target, and a statically identifiable initializer can provide a potential function target. The JSON export contains recorded graph edges and the override hierarchy; expanded virtual targets are computed by the query API.

## Limits

- Analysis covers the ASTs produced by the supplied compilation commands. Uncompiled conditional branches are absent. System-header occurrences are filtered, while user references to declarations in system headers and dependency fingerprints are retained.
- Indirect calls use conservative candidates. Whole-program dataflow, points-to/alias analysis, cross-TU receiver-type narrowing, runtime dispatch tracing and compiler-generated implicit destruction edges remain future extensions.
- Reads and writes describe Clang's symbol roles. Mutations through aliases, references passed to unknown functions, and indirect memory writes may need dataflow analysis.
- Positions are start locations. Macro spelling/expansion ranges, structured expression graphs, complete compiler-generated entities and precompiled-module dependency tracking are future extensions.
- Incremental invalidation records actual loaded files and expanded response files. Changes to toolchain binaries, environment variables, include search results for previously absent headers, and build-generated files outside captured dependencies may require regenerating the compilation database or creating a fresh index.
- Compile diagnostics are emitted during indexing. The persisted run statistics contain counts of failed TUs. The TUI reads the latest committed index and can refresh while another process indexes.
- FTS5 provides case-insensitive substring matching for queries of at least three Unicode codepoints; shorter queries use SQLite substring matching. Search results and edge queries have configurable limits, and recursive traversal has a caller-supplied depth.
- The IPC module supplies JSON export (format version 1), with a future transport boundary. A daemon and a full declarative graph query parser are later extensions.

Predefined and command-line macros with no physical definition are omitted from the macro symbol catalog. Their expanded AST and compilation-command configuration still participate in indexing and invalidation.

## Value flow

The indexer records declaration-level may-flow through explicit AST expression occurrences,
cast operations, field stores/loads, actual/formal arguments and return slots. DOT subgraphs
can be exported by the query/IPC modules, and TUI supports a value-flow relationship view.
See [value-flow semantics and limits](value-flow.md).

See the [compact storage and incremental analysis proposal](storage-design.md) for the measured layout experiment and migration plan.

## Editor boundary

The Neovim client owns window state, search debounce, navigation history, preview buffers and quickfix integration. It starts one query process lazily per active database, matches asynchronous replies by request ID and discards stale results. A separate indexing job can commit while the UI reads. The C++ process handles symbol identity, filters, source positions and call-context pairing. See [IPC v1](ipc.md). Development of the interactive UI targets Neovim first. The standalone TUI remains available for testing semantic features.
