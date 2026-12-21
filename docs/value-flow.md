# Value-flow graph

The semantic index includes a directed graph of potential value propagation, labelled
`ValueFlow`. A graph vertex is a declaration (parameter, local/global variable or
field), a concrete expression occurrence, or a function return slot. The existing
`Reads`, `Writes`, `Calls` and `References` relations remain available for navigation.

For example, the test project contains:

```cpp
struct A {
    int a{};
    int GetA() const;
    int GetTransformed() const;
};

void fooA(unsigned long long a, A& obj) {
    obj.a = static_cast<int>(a);
}

void fooAPtr(unsigned a, A* obj) {
    obj->a = transform(a);
}

int A::GetA() const {
    return this->a;
}

int A::GetTransformed() const {
    return transform(this->a);
}
```

The graph follows these paths:

- Parameter `fooA::a` → integral conversion → write occurrence `obj.a` → field declaration `A::a`.
- Parameter `fooAPtr::a` → implicit conversion → formal parameter of `transform` → its
  body operations → its return slot → the call-result occurrence → write occurrence `obj->a` → `A::a`.
- `A::a` → read occurrence `this->a` → return slot of `GetA`.
- `A::a` → read occurrence → argument conversion and `transform` → call result → return
  slot of `GetTransformed`.

The tests also include a function that ignores its parameter and returns a constant.
There is no invented dataflow edge from that parameter to its return slot.

## Explore the graph

Reindex an existing database once to collect value-flow data. The indexer revision
changed, so successfully indexed old contributions are replaced automatically.

```sh
cmake -S tests/fixture -B build/sample -G Ninja -DCMAKE_CXX_COMPILER=clang++
build/semgraph build/value-flow.sqlite index build/sample/compile_commands.json 4
build/semgraph build/value-flow.sqlite flow 'demo::A::a' both 8 text
build/semgraph build/value-flow.sqlite flow 'demo::A::a' in 10 dot > a-inputs.dot
build/semgraph build/value-flow.sqlite flow 'demo::A::a' out 10 dot > a-uses.dot
build/semgraph build/value-flow.sqlite flow 'demo::A::a' both 10 dot > a-flow.dot
dot -Tsvg a-flow.dot -o a-flow.svg
```

The optional last argument is the maximum number of graph nodes (default 500,
zero for unlimited). A node is a symbol or its occurrence in an active call context. Graphviz renders the actual persisted graph; the DOT format
uses solid edges for direct syntactic transfers and dashed edges for conservative
may-flow transfers. The selected anchor is highlighted. Incoming and outgoing
traversals begin separately at the anchor so `both` shows sources and uses without
following arbitrary alternating directions.

Open the TUI, search for `A::a kind:field`, and press `f` to toggle the value-flow
relationship tree. Use `h/l` to expand/collapse, Enter to follow a vertex and `o`
to open its source occurrence. `d` switches incoming, outgoing and both directions.
The named relation filter `ValueFlow` also works in the CLI and TUI. Search for
flow expressions explicitly with `flow:true` or `kind:flow-cast`,
`kind:flow-field-read`, `kind:flow-field-write`, `kind:flow-return`, etc.

```sh
build/semgraph build/value-flow.sqlite query relations 'of:demo::A::a ValueFlow dir:in'
build/semgraph build/value-flow.sqlite query symbols 'kind:parameter scope:demo::fooAPtr'
build/semgraph build/value-flow.sqlite query symbols 'kind:flow-return scope:demo::A::GetA'
```

## Model and accuracy

Expression vertices use source ranges, static Clang types and the enclosing symbol
to identify occurrences. Explicit casts and implicit value-changing conversions
are retained. Arguments link to their actual formal parameter; returned expressions
link to a canonical return slot and from there to the caller's result occurrence.
Argument/result edges carry a common call-site identifier in their JSON metadata. Flow walks, paths and graph slices maintain a call stack and match argument transfers to the return from the same call site. The TUI tree applies the same matching while expanding a branch.
The graph is persisted per compilation command alongside the existing relations.

The graph represents declaration-level possible value flow, with distinct field
access and write occurrence nodes. Transfers between occurrences and a field
declaration are potential because one declaration represents all object instances.
Call boundaries are also potential because formal parameters and return slots
summarize all call sites. Traversals that enter a function through an argument edge match the corresponding return edge. Graph slices keep separate visual vertices for the same declaration under different active call stacks, with source caller labels. An isolated anchor inside a function can
represent all possible callers. Field stores/loads discard the active call context because the field declaration summarizes instances. Direct transfers describe AST operations and do not assert
that a particular branch executes at runtime.

The analysis is flow-insensitive: it does not calculate reaching definitions,
prune unreachable paths, model individual heap objects, model lambda capture transfers, propagate pointer/reference
aliases, or resolve arbitrary memory locations. Unsupported expressions are
represented as opaque vertices. If an external function body is unavailable in the
compilation database, no argument-to-result dependency is assumed. The AST adapter
reuses Clang's resolved declarations, cast kinds, expression types and call
resolution. A subsequent flow-sensitive analysis can refine these edges with
Clang CFG and dataflow facilities.
