# brotable

A mutable, reactive, SIMD-JIT-compiled columnar table engine with zero third-party Arrow/Parquet/compression dependencies (powered by [`brass`](https://github.com/wlejon/brass), plus [`bronze`](https://github.com/wlejon/bronze) and [`brokernel`](https://github.com/wlejon/brokernel) when `BROTABLE_ENABLE_API=ON`).

Part of the [bro ecosystem](https://github.com/wlejon/bro/blob/main/docs/ecosystem.md), `brotable` sits between batch OLAP engines (DuckDB, Polars, Arrow Acero) and game-engine ECS containers (EnTT, Flecs) — built for real-time, frame-budget workloads with C++20, pure-C11, and Bronze JavaScript (`bro.table`) APIs.

## Quick Start

```cpp
#include "brotable/brotable.h"

auto tbl = std::make_shared<brotable::Table>(std::vector<brotable::ColumnDef>{
    {"id", brotable::ColType::I64},
    {"energy", brotable::ColType::F64},
});
brotable::ScalarValue row[] = {
    brotable::ScalarValue::makeI64(1),
    brotable::ScalarValue::makeF64(42.0),
};
tbl->appendRow(row);

brotable::QueryPlan plan;
auto energy = plan.exprs.col("energy");
plan.filters.push_back(plan.exprs.bin(
    brotable::ExprOp::Gt, energy, plan.exprs.lit(brotable::ScalarValue::makeF64(10.0))));
plan.selectItems.push_back({"id", plan.exprs.col("id"), brotable::ColType::I64});

auto snap = tbl->snapshot();
auto res = brotable::executeQuery(*snap, plan);
```

## Highlights

- **Mutable chunked columns (`Table`)**: 4,096-row chunks (`I32`–`F64`, `Bool`, `Dict`, `String`), unique `chunkId`s, per-chunk `dirtyVersion`, zero-copy external chunks, ring-buffer eviction, compaction, and O(1) COW `TableSnapshot`s.
- **Frame-budget reactivity & GPU packing**: `chunkId`-keyed `ReactiveQuery` reuses untouched chunks across mutations and evictions; `StreamIngestor` and `packDirtyChunksInto()` stream directly into AoS/SoA GPU vertex/instance buffers.
- **Windows & SIMD-JIT derived columns**: partitioned/ordered analytic and rolling frames (`RowNumber`, `Rank`, `Lag`, `CumSum`, `RollingAvg`, …) plus Brass-compiled derived columns.
- **Temporal & graph analytics**: `TableTimeline` (keyframes, sparse deltas, `"BRTL"` persistence, `diff`) and CSR `GraphIndex` (BFS, Dijkstra, WCC, Tarjan SCC, topological sort, dominators + retained weights).
- **Indexes & zero-copy I/O**: Hash, ordered Range, and 2D/3D Spatial (`AABB`, `Radius`, `kNN`) indexes; Arrow C Data/Stream, zero-copy `mmap` Arrow IPC, LZ4 Parquet, and `.brotable` v4.
- **Clean multi-language surface**: C++20 (`include/brotable/brotable.h`), pure-C11 (`include/brotable/brotable_c.h`), and optional Bronze JS binding (`brotable_api` / `include/brotable/api.h`).

## Measured Performance (Apple Silicon Release)

| Operation | Dataset | Latency |
|---|---|---|
| CSR graph build (`GraphIndex::build`) | 50,000 nodes / edges | ~1.97 ms |
| Dominator tree + retained weights | 50,000 nodes | ~1.74 ms |
| Partitioned `RollingAvg` window | 100,000 rows | ~21.1 ms |
| Full AoS GPU vertex pack | 100,000 rows | ~0.56 ms |
| Single dirty chunk GPU pack | 4,096 rows (of 100K) | ~0.022 ms |
| Zero-copy Arrow IPC `mmap` open | 100,000 rows | ~1.03 ms |

## Explicit Non-Goals

`brotable` targets embedded, real-time, flat-columnar workloads and does not aim to replace full OLAP engines:

- No nested Arrow/Parquet types (`List`, `Struct`, `Map`, `Union`).
- No out-of-core / distributed SQL planner or spill-to-disk hash joins.
- No ACID multi-writer WAL transactions or SQL parser (queries use typed IR / host builders).
- Arrow IPC body buffers stay uncompressed for direct zero-copy `mmap` (use Parquet or `.brotable` v4 for on-disk LZ4).

## Building & Testing

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
ctest --test-dir build --output-on-failure
```

A top-level build includes `brotable_api` (bringing in `bronze` and `brokernel`); pass `-DBROTABLE_ENABLE_API=OFF` to build the engine alone. Installs CMake config files, `brotable.pc`, and optional shared library (`-DBROTABLE_BUILD_SHARED=ON`).

## Documentation

| Document | Contents |
|---|---|
| [Embedding & Modules](docs/embedding.md) | Full capability breakdown, CMake/`pkg-config` install, options, and `brotable_api` host integration |
| [Examples](examples/) | Standalone C11 (`c_query`) and C++20 (`cpp_query`) programs |

## License

MIT (see [`LICENSE`](LICENSE)).
