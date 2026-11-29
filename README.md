# brotable

A lightweight, mutable, reactive, SIMD-JIT-compiled columnar table engine powered by [`brass`](https://github.com/wlejon/brass).

## Features

- **Mutable chunked columnar storage (`Table`):** fixed 4096-row chunks with row append, typed batch append, zero-copy external buffers (`appendZeroCopyChunk`), ring-buffer eviction (`evictOldestChunks`), tombstones & compaction, and immutable O(1) copy-on-write `TableSnapshot`s with per-chunk `dirtyVersion` tracking.
- **Temporal timeline & playback (`TableTimeline`):** sparse row/cell delta log with periodic COW keyframes, scrub cache (`snapshotAt` / `materializeAt`), diffs, ring-buffered history, and `"BRTL"` binary persistence.
- **Graph index & dominator trees (`GraphIndex`):** CSR forward/reverse adjacency over edge tables with BFS, Dijkstra shortest path, WCC/SCC components, topological sort, and Cooper–Harvey–Kennedy dominator + retained-weight analysis.
- **Window functions & derived columns (`evaluateWindows`, `QueryPlan::windows`, `materializeDerivedColumns`):** partitioned/ordered `RowNumber`, `Rank`, `DenseRank`, `Lag`/`Lead`/`Delta`, `CumSum`, and `RollingSum`/`Avg`/`Min`/`Max`, plus Brass SIMD-JIT computed columns.
- **Streaming ingest & dense buffer packing (`StreamIngestor`, `packSnapshotInto`, `packDirtyChunksInto`):** lock-free consumer handoff from producer threads plus AoS/SoA GPU vertex/instance buffer packing with incremental dirty-chunk updates.
- **Apache Arrow C Data & Stream interop (`table_arrow.h`):** zero-copy `ArrowSchema`, `ArrowArray`, and `ArrowArrayStream` export/import with dictionary, UTF-8, bool bit-packing, and validity bitmap translation.
- **Reactive incremental views (`ReactiveQuery`):** re-evaluates only dirty chunks across filters, grouped/ungrouped aggregations, and joins.
- **Built-in multi-modal indexes:** Hash index, ordered Range index (`<`, `<=`, `>`, `>=`, top-K), and 2D/3D Spatial grid index (`AABB` and `Radius`).
- **Brass SIMD JIT & fused UDFs:** compiles expression filters, projections, scatter updates, and aggregations directly to native machine code (`CompiledPlanCache`).
- **Zero-dependency I/O:** zero-copy `mmap` read-only snapshots (`.brotable` v1–v3), LZ4-compressed snapshots (v4), streaming CSV ingest, and flat-column Parquet read/write.
- **Clean C++20 & pure-C11 APIs:** `include/brotable/brotable.h` and `include/brotable/brotable_c.h`.

## Building & Testing

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
ctest --test-dir build --output-on-failure
```

## Embedding & Packaging

`brotable` installs CMake config files (`find_package(brotable CONFIG REQUIRED)`), a relocatable `pkg-config` file (`brotable.pc`), and an optional shared library (`-DBROTABLE_BUILD_SHARED=ON`).

See [`docs/embedding.md`](docs/embedding.md) and [`examples/`](examples/).

## License

MIT (see [`LICENSE`](LICENSE)).
