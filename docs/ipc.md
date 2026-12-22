# Searchpp IPC v1

Run `semgraph DB serve` as a child process with stdin and stdout pipes. It requires an existing SQLite schema 1 or 2 index. The connection is read-only. Each request uses a fresh snapshot, so committed updates from a separate index job become visible without restarting. Switching to a different file requires a new process. EOF on stdin exits. Diagnostics go to stderr.

The wire format is a JSON-RPC 2.0 subset. Send one UTF-8 object per line, with named parameters and a string or integer ID. Every response occupies one line and echoes that ID. A single pipe read can split or combine responses. Requests execute sequentially. Notifications have no reply. No batch calls, cancellation, TCP listener or LSP framing.

```sh
build/semgraph project.sqlite serve <<'EOF_RPC'
{"jsonrpc":"2.0","id":1,"method":"stats"}
{"jsonrpc":"2.0","id":2,"method":"symbols","params":{"query":"kind:field scope:demo::A"}}
{"jsonrpc":"2.0","id":3,"method":"relations","params":{"symbol":"demo::A::a","query":"Writes dir:in"}}
{"jsonrpc":"2.0","id":4,"method":"flow","params":{"symbol":"demo::A::a","direction":"both","depth":10,"limit":120}}
EOF_RPC
```

| Method | Parameters | Result |
|---|---|---|
| stats | none | protocol, units, symbols, edges |
| symbols | optional query, limit | items, truncated |
| at | file (canonical absolute path), line, column, optional limit | items, truncated. Use the first byte of the identifier. |
| relations | symbol or an of: anchor inside query, optional query and limit | anchor symbol, items with edge data, direction, target and contextName when resolved, truncated |
| flow | symbol, optional direction (in, out, both), depth (1–32), limit | anchor vertex ID, vertices, arcs, truncated |

Symbols include id, name, kind, type, definition, file, line and column. Positions are one-based byte coordinates. Use IDs for overloads. Symbol and relation query strings use the [CLI filters](../README.md#cli-query-cookbook). List limits default to 100 per direction, graph limits to 120 vertices. The maximum limit is 500. A limit inside the query can only narrow the request. Truncation signals a size cutoff, independently of graph depth.

Edges include from, to, kind, potential, type, context, location and optional arguments. Within flow, endpoints refer to the contextual vertex key in `vertex`, while `id` remains the canonical symbol ID. Preserve both when following branches. The `frames` array describes the call context.

Errors return an error object with code and message. Parse error, invalid request, unknown method, invalid parameters and internal error use -32700, -32600, -32601, -32602 and -32603 respectively. The next valid line remains usable. Indexing uses the existing CLI in a separate process. Only run it with trusted compilation commands.
