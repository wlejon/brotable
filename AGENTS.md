# AGENTS.md — brotable

## Role & Boundaries

`brotable` is a mutable, reactive, SIMD-JIT-compiled columnar table engine built over `brass` for real-time, frame-budget workloads. It provides C++20 (`brotable.h`), pure-C11 (`brotable_c.h`), and optional Bronze JavaScript (`brotable_api` / `bro.table`) APIs.

- **Zero third-party Arrow/Parquet/compression deps**: Arrow C Data/IPC, Parquet/LZ4, and `.brotable` v4 codecs are self-contained. The core engine depends only on `brass` (plus `bronze` and `brokernel` when `BROTABLE_ENABLE_API=ON`).
- **Scope**: flat-columnar 4,096-row chunk tables, COW snapshots, reactive chunk queries, window/group-by/SIMD-JIT query execution, CSR graphs, timelines, hash/range/spatial indexes, and AoS/SoA GPU buffer packing. No nested Arrow/Parquet types, distributed SQL planner, or multi-writer ACID WAL.

## Build & Test

Requires CMake 3.24+ and a C++20 compiler. Dependencies (`brass`, plus `bronze` and `brokernel` when `BROTABLE_ENABLE_API=ON`) resolve via `cmake/bro_deps.cmake` from sibling `../<name>` trees or `main`.

```bash
# Linux / macOS (Ninja)
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure

# Engine-only build (no bronze / brokernel)
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBROTABLE_ENABLE_API=OFF
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure

# Windows (MSVC)
cmake -B build
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure
```

## CMake Options & Targets

| Option / Target | Default / Type | Purpose |
|---|---|---|
| `BROTABLE_ENABLE_API` | `PROJECT_IS_TOP_LEVEL` | Builds `brotable_api` (`bro.table`; brings in `bronze` and `brokernel_api`) |
| `BROTABLE_BUILD_TESTS` | `PROJECT_IS_TOP_LEVEL` | Builds 11 CTest suites and `brotable_c_headers_check` |
| `BROTABLE_BUILD_BENCH` | `PROJECT_IS_TOP_LEVEL` | Builds `brotable_bench` |
| `BROTABLE_BUILD_SHARED` | `OFF` | Builds `brotable_shared` (`brotable::shared`) |
| `BROTABLE_INSTALL` | `PROJECT_IS_TOP_LEVEL` | Installs headers (excluding `api.h`), CMake config, `brotable.pc` |
| `brotable` (`brotable::brotable`) | Static lib | Core C++20 + C11 columnar table and query engine |
| `brotable_shared` (`brotable::shared`) | Optional `SHARED` lib | Shared library (`OUTPUT_NAME brotable`) |
| `brotable_api` | Static lib | Bronze JS binding (`src/api/`, links `brotable`, `brokernel_api`, `bronze_runtime_shared`) |
| `brotable_c_headers_check` | Static C11 target | Compiles `test_c_headers.c` with `-std=c11 -Wall -Wextra -Werror` |

11 CTest suites: `brotable_test`, `brotable_advanced_test`, `brotable_production_test`, `brotable_m2_test`, `brotable_timeline_test`, `brotable_graph_test`, `brotable_window_test`, `brotable_stream_test`, `brotable_arrow_test`, `brotable_arrow_ipc_test`, and `brotable_c_api_test`.

## Repository Layout

```
include/brotable/   Public C++20 headers (brotable.h, table_*.h, query_*.h), brotable_c.h, api.h
src/                Table storage, indexes, codecs/CSV/Parquet/Arrow IPC, reactive/timeline/graph/stream,
                    query IR/eval/JIT/SIMD/groupby/window, brotable_c*.cpp
src/api/            Bronze JS bindings (bro.table)
tests/              11 CTest executables, brotable_c_headers_check, brotable_bench
examples/           Standalone C11 (c_query) and C++20 (cpp_query) programs
docs/               embedding.md
```

## Load-Bearing Invariants

- **Zero external data-format dependencies**: never add Apache Arrow, Parquet, or external LZ4/compression third-party dependencies.
- **Strict C11 header check**: `include/brotable/brotable_c.h` must compile cleanly under `-std=c11 -Wall -Wextra -Werror` (`brotable_c_headers_check`).
- **Chunk reactivity & zero-copy Arrow IPC**: preserve monotonic `chunkId` / `dirtyVersion` semantics for `ReactiveQuery` and `packDirtyChunksInto()`, and keep Arrow IPC body buffers uncompressed for zero-copy `mmap`.
- **Standalone install boundary**: `include/brotable/api.h` stays excluded from `BROTABLE_INSTALL` so standalone installed packages do not require `bronze`.
- **File size limit**: keep every source and header file strictly under 1,000 lines; decompose growing modules.
- **Ecosystem workflow**: edit sibling repos (`brass`, `bronze`, `brokernel`) in `../<name>`, never under `_deps/<name>-src/`. Ecosystem dependencies track `main` via `cmake/bro_deps.cmake` (release tags lock commits via `cmake/bro_lock.cmake`).
