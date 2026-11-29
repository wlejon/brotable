# brotable

A zero-dependency, mutable, reactive, SIMD-JIT-compiled columnar table engine powered by [`brass`](https://github.com/wlejon/brass).

## Positioning

`brotable` sits between batch OLAP engines (DuckDB, Polars, Arrow Acero) and game-engine ECS containers (EnTT, Flecs):

- **Frame-budget reactivity & GPU bridging:** 4096-row chunks with process-wide unique `chunkId`s, per-chunk `dirtyVersion` tracking, `chunkId`-keyed incremental `ReactiveQuery` reuse across appends & ring evictions, and AoS/SoA GPU buffer packing (`packDirtyChunksInto` / `packChunkInto`).
- **Integrated temporal & graph analytics:** built-in `TableTimeline` (keyframes + sparse delta log + `"BRTL"` persistence) and CSR `GraphIndex` (BFS, Dijkstra, Tarjan SCC, WCC, Cooper–Harvey–Kennedy dominators & retained weights) operating directly on `TableSnapshot`s.
- **Zero-dependency Arrow & Parquet interoperability:** Arrow C Data/Stream Interface (`table_arrow.h`), zero-dependency Apache Arrow IPC Stream & `"ARROW1"` File reader/writer with 64-byte aligned zero-copy `mmap` (`table_arrow_ipc.h`), and flat-column Parquet with LZ4 compression.

## Core Capabilities

- **Mutable chunked columnar storage (`Table`):** `I32`, `U32`, `I64`, `U64`, `F32`, `F64`, `Bool`, `Dict`, `String` columns in 4096-row chunks with zero-copy external buffers (`appendZeroCopyChunk`), ring-buffer eviction (`evictOldestChunks`), tombstones/compaction, and O(1) COW `TableSnapshot`s.
- **Temporal timeline & playback (`TableTimeline`):** sparse row/cell delta log, periodic COW keyframes, scrub cache (`snapshotAt` / `materializeAt`), `diff(t0, t1)`, and `"BRTL"` file format.
- **Graph index & dominators (`GraphIndex`):** CSR forward/reverse adjacency over edge tables with `bfs`, `shortestPath`, `connectedComponents` (WCC & Tarjan SCC), `topologicalSort`, `subgraphEdges`, and `dominators` + retained weights.
- **Window functions & derived columns (`evaluateWindows`, `QueryPlan::windows`, `materializeDerivedColumns`):** partitioned/ordered `RowNumber`, `Rank`, `DenseRank`, `Lag`, `Lead`, `Delta`, `CumSum`, `RollingSum`, `RollingAvg`, `RollingMin`, `RollingMax`, plus Brass SIMD-JIT derived columns.
- **Streaming ingest & GPU packing (`StreamIngestor`, `packSnapshotInto`, `packDirtyChunksInto`, `packChunkInto`):** lock-free consumer handoff from producer threads plus single-chunk and dirty-chunk AoS/SoA vertex/instance buffer packing.
- **Reactive incremental views (`ReactiveQuery`):** `chunkId`-keyed incremental cache that reuses untouched chunks across mutations, chunk appends, sliding ring evictions, and detached `refreshFromSnapshot` calls.
- **Multi-modal indexes:** Hash index, ordered Range index, and 2D/3D Spatial grid index (`AABB`, `Radius`, `kNN`).
- **Clean C++20 & pure-C11 APIs:** `include/brotable/brotable.h` and `include/brotable/brotable_c.h`.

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

`brotable` is intentionally focused on embedded, real-time, flat-columnar workloads and does **not** aim to replace full OLAP/database engines:

- No nested Arrow/Parquet types (`List`, `Struct`, `Map`, `Union`).
- No out-of-core / multi-terabyte distributed SQL query planner or spill-to-disk hash joins.
- No ACID multi-writer WAL transactions or SQL parser (queries are constructed via typed IR / host language builders).
- Arrow IPC body buffers are stored uncompressed so `mmapArrowIpcFile` maps pages directly zero-copy (use Parquet or `.brotable` v4 when on-disk LZ4 compression is preferred).

## Building & Testing

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
ctest --test-dir build --output-on-failure
```

A top-level build also builds the JavaScript binding (below), which brings in bronze and brokernel (`../bronze`, `../brokernel`, else fetched); `-DBROTABLE_ENABLE_API=OFF` builds the engine alone.

## JavaScript Binding (`brotable_api`)

`src/api/` is `bro.table` for a [bronze](https://github.com/wlejon/bronze) host: `Table`, `TableSnapshot`, the expression/query builder, indexes, reactive queries, windows, timelines, graphs, streams, CSV/Parquet/Arrow IPC and `.brotable` IO, and columns packed into or viewed as brokernel `KernelBuffer`s (a GPU buffer on the thread's kernel device, `brokernel::api::gpuDevice`, else a host one). The host's half is [`include/brotable/api.h`](include/brotable/api.h): `installTable()` mounts it in a realm, `setPathResolver` resolves the paths a program names (each asked of bronze's access gate before a file is opened), `addExtension` adds members joining tables to the host's other values (bro adds `toTensor` / `fromTensor` this way), and `tableOf` / `snapshotOf` / `wrapTable` / `wrapSnapshot` move tables across the boundary. The shape a program sees is documented in bro's `docs/table-api.js`.

## Embedding & Packaging

`brotable` installs CMake config files (`find_package(brotable CONFIG REQUIRED)`), a relocatable `pkg-config` file (`brotable.pc`), and an optional shared library (`-DBROTABLE_BUILD_SHARED=ON`).

See [`docs/embedding.md`](docs/embedding.md) and [`examples/`](examples/).

## License

MIT (see [`LICENSE`](LICENSE)).
