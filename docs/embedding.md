# Embedding brotable

`brotable` is a mutable, reactive, SIMD-JIT columnar table engine built on [`brass`](https://github.com/wlejon/brass), exposing both a C++20 API (`include/brotable/brotable.h`) and a pure-C11 API (`include/brotable/brotable_c.h`).

## Capability Modules

All headers live under `include/brotable/` and are also exported via the C11 API (`brotable_c.h`):
- `table.h` — mutable chunked storage, COW snapshots, `appendZeroCopyChunk()`, `evictOldestChunks()`
- `table_timeline.h` — `TableTimeline` temporal delta log, keyframe playback, scrubbing, `"BRTL"` serialization
- `table_graph.h` — `GraphIndex` CSR traversal, shortest paths, SCC/WCC, dominator + retained-weight trees
- `query_window.h` — `evaluateWindows()` analytic & rolling frames (`QueryPlan::windows`) and `materializeDerivedColumns()`
- `table_stream.h` — `StreamIngestor` producer-consumer queue and `packSnapshotInto()`/`packDirtyChunksInto()` AoS/SoA GPU packers
- `table_arrow.h` — Apache Arrow C Data (`ArrowSchema`/`ArrowArray`) & C Stream (`ArrowArrayStream`) zero-copy interop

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

## Standalone Examples

- [examples/c_query](../examples/c_query/) — pure-C11 table creation, grouped aggregation, and reactive refresh
- [examples/cpp_query](../examples/cpp_query/) — C++20 spatial index + SIMD-JIT filter/projection
