#pragma once

#include "brotable/table.h"
#include "brotable/table_types.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace brotable {

struct StreamOptions {
    size_t maxChunks = 0;         // 0 = unbounded; >0 = ring-buffer max chunks in target Table after drain
    size_t maxPendingChunks = 64; // bounded producer->consumer queue depth
    bool dropOnOverflow = false;  // when true, drops incoming rows/chunks if pending queue is full
};

struct StreamStats {
    uint64_t rowsPushed = 0;
    uint64_t rowsPublished = 0;
    uint64_t chunksPublished = 0;
    uint64_t chunksEvicted = 0;
    uint64_t droppedRows = 0;
    size_t pendingChunks = 0;
};

/// Thread-safe producer->consumer staged chunk ingestor supporting scalar rows,
/// typed column batches, zero-copy external chunks, and bounded ring-buffer eviction.
class StreamIngestor {
public:
    StreamIngestor(Schema schema, StreamOptions opts = {},
                   std::shared_ptr<StringDictionary> dict = nullptr);

    const Schema& schema() const { return schema_; }
    const StreamOptions& options() const { return opts_; }

    /// Thread-safe producer APIs (never lock target Table / snapshots):
    bool pushRow(std::span<const ScalarValue> values);
    size_t pushTypedBatch(uint32_t count, const void* const* colData);
    bool pushZeroCopyChunk(uint32_t rowCount,
                           std::span<const Table::ZeroCopyColumnRef> cols);
    void flush();

    /// Consumer-thread APIs:
    size_t drain(Table& targetTable);
    std::shared_ptr<const TableSnapshot> drainAndSnapshot(Table& targetTable);

    StreamStats stats() const;

private:
    void initStagingChunk();
    bool enqueueFinishedStagingLocked();

    Schema schema_;
    StreamOptions opts_;
    std::shared_ptr<StringDictionary> dict_;

    mutable std::mutex mutex_;
    TableChunk staging_;
    bool hasStaging_ = false;
    std::deque<TableChunk> pending_;

    uint64_t rowsPushed_ = 0;
    uint64_t rowsPublished_ = 0;
    uint64_t chunksPublished_ = 0;
    uint64_t chunksEvicted_ = 0;
    uint64_t droppedRows_ = 0;
};

enum class PackDtype : uint8_t { F32 = 0, F64 = 1, I32 = 2, U32 = 3 };
enum class PackLayout : uint8_t { AoS = 0, SoA = 1 };

struct PackField {
    std::string colName;
    int32_t colIdx = -1;
    PackDtype dtype = PackDtype::F32;
    double scale = 1.0;
    double bias = 0.0;
    uint32_t byteOffset = UINT32_MAX;  // UINT32_MAX = pack tightly after previous field
};

struct PackSpec {
    PackLayout layout = PackLayout::AoS;
    std::vector<PackField> fields;
    uint32_t aosStrideBytes = 0;       // 0 = tight sum of field sizes
};

struct PackResult {
    bool ok = true;
    std::string error;
    size_t rowsPacked = 0;
    size_t bytesWritten = 0;
    size_t strideBytes = 0;
    size_t chunksTouched = 0;
};

size_t packDtypeSize(PackDtype dt) noexcept;
size_t computePackedBytes(const PackSpec& spec, size_t rowCount, size_t* outStride = nullptr);

/// Packs all alive rows of `snap` straight into caller-owned `dst` buffer (AoS or SoA).
PackResult packSnapshotInto(const TableSnapshot& snap, const PackSpec& spec,
                            void* dst, size_t dstBytes);

/// Packs selected `rows` (e.g. query filter or graph BFS output) straight into `dst`.
PackResult packSelectionInto(const TableSnapshot& snap, std::span<const RowLoc> rows,
                             const PackSpec& spec, void* dst, size_t dstBytes);

/// Incremental dirty-chunk GPU buffer update (AoS layout only):
/// rewrites only chunks with `dirtyVersion > sinceVersion` at their row offset in `dst`.
PackResult packDirtyChunksInto(const TableSnapshot& snap, uint64_t sinceVersion,
                               const PackSpec& spec, void* dst, size_t dstBytes);

/// Packs a single chunk's alive rows densely into `dst` (AoS layout only) for fixed-slot GPU rings.
PackResult packChunkInto(const TableSnapshot& snap, size_t chunkIdx,
                         const PackSpec& spec, void* dst, size_t dstBytes);

}  // namespace brotable
