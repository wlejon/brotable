# brotable

A lightweight, mutable, reactive, SIMD-JIT-compiled columnar table engine powered by [`brass`](https://github.com/wlejon/brass).

## Features

- **Mutable chunked columnar storage (`Table`):** fixed 4096-row chunks with row append, typed batch append, in-place cell mutation, tombstones & compaction, and immutable O(1) copy-on-write `TableSnapshot`s with per-chunk `dirtyVersion` tracking.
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
