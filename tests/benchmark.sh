#!/usr/bin/env bash
set -euo pipefail

build_dir=$(realpath "${1:-build}")
tu_count=${2:-100}
jobs=${3:-4}
if [[ ! "$tu_count" =~ ^[1-9][0-9]*$ || ! "$jobs" =~ ^[1-9][0-9]*$ ]]; then
    echo "TU count and jobs must be positive integers" >&2
    exit 1
fi
work_dir=$(mktemp -d "$build_dir/benchmark.XXXXXX")
cd "$work_dir"
cat > shared.hpp <<'SOURCE'
#pragma once
struct Base {
    virtual int calc(int input) { return input; }
    virtual ~Base() = default;
};
template<class T> struct Derived : Base {
    T value{};
    int calc(int input) override { value += input; return value; }
};
template<class T> T twice(T n) { return n+n; }
SOURCE
cat > CMakeLists.txt <<'CMAKE'
cmake_minimum_required(VERSION 3.27)
project(semgraph_benchmark LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 26)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
file(GLOB sources CONFIGURE_DEPENDS unit*.cpp)
add_library(workload STATIC ${sources})
CMAKE
for ((i=0;i<tu_count;i++)); do
    cat > "unit$i.cpp" <<SOURCE
#include "shared.hpp"
int worker$i(Base& base, int input) {
    Derived<int> value;
    return base.calc(input) + value.calc(twice(input)) + $i;
}
SOURCE
done
cmake -S . -B compilation -G Ninja -DCMAKE_CXX_COMPILER=clang++ >/dev/null
echo "Workload: $tu_count translation units, $jobs workers, $work_dir"
echo "Cold index"
"$build_dir/semgraph" graph.sqlite index compilation/compile_commands.json "$jobs" 2>cold.log
echo "Unchanged index"
"$build_dir/semgraph" graph.sqlite index compilation/compile_commands.json "$jobs" 2>warm.log
echo "Shared-header edit"
echo 'struct NewType {};' >> shared.hpp
"$build_dir/semgraph" graph.sqlite index compilation/compile_commands.json "$jobs" 2>incremental.log
echo "Adjacency benchmark"
"$build_dir/semgraph" graph.sqlite bench
