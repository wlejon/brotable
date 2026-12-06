# Embedding brotable

`brotable` is a mutable, reactive, SIMD-JIT columnar table engine built on [`brass`](https://github.com/wlejon/brass), exposing both a C++20 API (`include/brotable/brotable.h`) and a pure-C11 API (`include/brotable/brotable_c.h`).

## Capability Modules

All public headers live under `include/brotable/` and are also exposed through the C11 API (`brotable_c.h`):

- **Mutable chunked storage (`table.h`)**: `I32`, `U32`, `I64`, `U64`, `F32`, `F64`, `Bool`, `Dict`, and `String` columns stored in 4,096-row chunks with process-wide unique `chunkId`s, per-chunk `dirtyVersion` tracking, zero-copy external buffers (`appendZeroCopyChunk()`), ring-buffer eviction (`evictOldestChunks()`), tombstones/compaction, and O(1) COW `TableSnapshot`s.
- **Temporal timeline & playback (`table_timeline.h`)**: `TableTimeline` sparse row/cell delta log, periodic COW keyframes, scrub cache (`snapshotAt()` / `materializeAt()`), `diff(t0, t1)`, and `"BRTL"` file format persistence.
- **Graph index & dominators (`table_graph.h`)**: `GraphIndex` CSR forward/reverse adjacency over edge tables with `bfs`, `shortestPath` (Dijkstra), `connectedComponents` (WCC & Tarjan SCC), `topologicalSort`, `subgraphEdges`, and Cooper–Harvey–Kennedy `dominators` with retained weights, operating directly on `TableSnapshot`s.
- **Window functions & derived columns (`query_window.h`)**: `evaluateWindows()` (`QueryPlan::windows`) with partitioned/ordered `RowNumber`, `Rank`, `DenseRank`, `Lag`, `Lead`, `Delta`, `CumSum`, `RollingSum`, `RollingAvg`, `RollingMin`, and `RollingMax`, plus `materializeDerivedColumns()` via Brass SIMD-JIT.
- **Reactive incremental views**: `ReactiveQuery` maintains a `chunkId`-keyed incremental cache that reuses untouched chunks across mutations, chunk appends, sliding ring evictions, and detached `refreshFromSnapshot()` calls.
- **Multi-modal indexes**: Hash index, ordered Range index, and 2D/3D Spatial grid index (`AABB`, `Radius`, `kNN`).
- **Streaming ingest & GPU packing (`table_stream.h`)**: `StreamIngestor` lock-free producer-consumer handoff plus `packSnapshotInto()`, `packDirtyChunksInto()`, and `packChunkInto()` for single-chunk and dirty-chunk AoS/SoA vertex/instance buffer packing.
- **Zero-dependency Arrow, Parquet & `.brotable` I/O**: Apache Arrow C Data (`ArrowSchema`/`ArrowArray`) and C Stream (`ArrowArrayStream`) interfaces (`table_arrow.h`); Apache Arrow IPC Stream and `"ARROW1"` File reader/writer with 64-byte aligned zero-copy `mmap` (`table_arrow_ipc.h`); flat-column Parquet with LZ4 compression; and `.brotable` v4 on-disk format.

## Installing

Build and install from a checkout that also has `brass` (either installed beforehand via `CMAKE_PREFIX_PATH` or resolved from `../brass` / `bro_dependency`):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DBROTABLE_BUILD_TESTS=OFF -DBROTABLE_BUILD_BENCH=OFF
cmake --build build -j 4
cmake --install build --prefix /opt/brotable
```

CMake options:
- `BROTABLE_BUILD_TESTS` (default `ON` when top-level): build the unit test executables.
- `BROTABLE_BUILD_BENCH` (default `ON` when top-level): build `brotable_bench`.
- `BROTABLE_BUILD_SHARED` (default `OFF`): also build a shared library (`brotable::shared`).
- `BROTABLE_ENABLE_API` (default `ON` when top-level): build the Bronze JavaScript binding (`brotable_api`), which pulls in `bronze` and `brokernel` (`../bronze`, `../brokernel`, else fetched). Set `OFF` to build the C++/C engine alone.
- `BROTABLE_INSTALL` (default `ON` when top-level): install headers, libraries, `brotableConfig.cmake`, and `brotable.pc`.

## Consuming via CMake (`find_package`)

Both `brass` and `brotable` prefixes should be visible in `CMAKE_PREFIX_PATH` (or installed into the same prefix):

```cmake
find_package(brotable CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE brotable::brotable) # or brotable::shared
```

## Consuming via `pkg-config`

`brotable.pc` uses relocatable `${pcfiledir}` paths and declares `Requires: brass`:

```bash
cc -std=c11 main.c $(PKG_CONFIG_PATH=/opt/brotable/lib/pkgconfig:/opt/brass/lib/pkgconfig pkg-config --cflags --libs --static brotable) -o app
```

## JavaScript Binding (`brotable_api`)

`src/api/` implements `bro.table` for a [bronze](https://github.com/wlejon/bronze) host, exposing `Table`, `TableSnapshot`, the expression/query builder, indexes, reactive queries, windows, timelines, graphs, streams, CSV/Parquet/Arrow IPC/`.brotable` I/O, and columns packed into or viewed as `brokernel` `KernelBuffer`s (GPU buffer on `brokernel::api::gpuDevice` when present, otherwise a host buffer).

Host integration lives in [`include/brotable/api.h`](../include/brotable/api.h):
- `installTable()` mounts `bro.table` in a realm.
- `setPathResolver()` resolves user-provided paths (each checked against bronze's access gate before opening files).
- `addExtension()` attaches host-specific members (for example, `bro` adds `toTensor` and `fromTensor`).
- `tableOf()`, `snapshotOf()`, `wrapTable()`, and `wrapSnapshot()` pass tables across the C++/JS boundary.

The JavaScript surface is documented in `bro`'s `docs/table-api.js`.

## Standalone Examples

- [examples/c_query](../examples/c_query/) — pure-C11 table creation, grouped aggregation, and reactive refresh
- [examples/cpp_query](../examples/cpp_query/) — C++20 spatial index + SIMD-JIT filter/projection
