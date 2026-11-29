#include "brotable/table_stream.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace brotable {

namespace {

bool resolvePackSpec(const TableSnapshot& snap, const PackSpec& spec,
                     std::vector<size_t>& outCols,
                     std::vector<uint32_t>& outOffsets,
                     size_t& outStride,
                     std::string& outError) {
    if (spec.fields.empty()) {
        outError = "PackSpec has no fields";
        return false;
    }
    const size_t nFields = spec.fields.size();
    outCols.resize(nFields);
    outOffsets.resize(nFields);

    uint32_t cursor = 0;
    uint32_t maxEnd = 0;
    for (size_t i = 0; i < nFields; ++i) {
        const auto& f = spec.fields[i];
        int idx = f.colIdx;
        if (idx < 0 && !f.colName.empty()) {
            idx = snap.findColumn(f.colName);
        }
        if (idx < 0 || static_cast<size_t>(idx) >= snap.columnCount()) {
            outError = "PackSpec unknown column: " + f.colName;
            return false;
        }
        const ColType ct = snap.schema.columns[static_cast<size_t>(idx)].type;
        if (ct == ColType::String) {
            outError = "PackSpec does not support variable-length String column: " +
                       snap.schema.columns[static_cast<size_t>(idx)].name;
            return false;
        }
        outCols[i] = static_cast<size_t>(idx);
        const uint32_t sz = static_cast<uint32_t>(packDtypeSize(f.dtype));
        const uint32_t off = (f.byteOffset != UINT32_MAX) ? f.byteOffset : cursor;
        outOffsets[i] = off;
        cursor = off + sz;
        maxEnd = std::max(maxEnd, off + sz);
    }
    outStride = (spec.aosStrideBytes > 0) ? std::max<size_t>(spec.aosStrideBytes, maxEnd)
                                          : static_cast<size_t>(maxEnd);
    return true;
}

inline double readColAsDouble(const ColumnChunk& col, uint32_t row) {
    if (col.isNull(row)) return 0.0;
    switch (col.type()) {
        case ColType::I32: return static_cast<double>(col.as<int32_t>()[row]);
        case ColType::U32:
        case ColType::Dict: return static_cast<double>(col.as<uint32_t>()[row]);
        case ColType::I64: return static_cast<double>(col.as<int64_t>()[row]);
        case ColType::U64: return static_cast<double>(col.as<uint64_t>()[row]);
        case ColType::F32: return static_cast<double>(col.as<float>()[row]);
        case ColType::F64: return col.as<double>()[row];
        case ColType::Bool: return col.as<uint8_t>()[row] ? 1.0 : 0.0;
        case ColType::String: return 0.0;
    }
    return 0.0;
}

inline void writePackedScalar(uint8_t* dst, PackDtype dt, double v) {
    switch (dt) {
        case PackDtype::F32: {
            float fv = static_cast<float>(v);
            std::memcpy(dst, &fv, sizeof(float));
            break;
        }
        case PackDtype::F64:
            std::memcpy(dst, &v, sizeof(double));
            break;
        case PackDtype::I32: {
            int32_t iv = static_cast<int32_t>(std::llround(v));
            std::memcpy(dst, &iv, sizeof(int32_t));
            break;
        }
        case PackDtype::U32: {
            uint32_t uv = (v < 0.0) ? 0u : static_cast<uint32_t>(v + 0.5);
            std::memcpy(dst, &uv, sizeof(uint32_t));
            break;
        }
    }
}

void packChunkRowsAoS(const TableSnapshot::FrozenChunk& fc,
                      const std::vector<size_t>& colIndices,
                      const std::vector<PackField>& fields,
                      const std::vector<uint32_t>& offsets,
                      size_t stride,
                      uint8_t* outBase,
                      size_t& ioOutRow) {
    const size_t nFields = fields.size();
    for (uint32_t r = 0; r < fc.rowCount; ++r) {
        if (!fc.isAlive(r)) continue;
        uint8_t* rowDst = outBase + ioOutRow * stride;
        for (size_t fi = 0; fi < nFields; ++fi) {
            double val = readColAsDouble(*fc.columns[colIndices[fi]], r);
            val = val * fields[fi].scale + fields[fi].bias;
            writePackedScalar(rowDst + offsets[fi], fields[fi].dtype, val);
        }
        ++ioOutRow;
    }
}

}  // namespace

StreamIngestor::StreamIngestor(Schema schema, StreamOptions opts,
                               std::shared_ptr<StringDictionary> dict)
    : schema_(std::move(schema)),
      opts_(opts),
      dict_(dict ? std::move(dict) : std::make_shared<StringDictionary>()) {
    initStagingChunk();
}

void StreamIngestor::initStagingChunk() {
    staging_ = TableChunk{};
    staging_.columns.reserve(schema_.size());
    for (const auto& def : schema_.columns) {
        staging_.columns.push_back(ColumnChunk::create(def.type));
    }
    hasStaging_ = true;
}

bool StreamIngestor::enqueueFinishedStagingLocked() {
    if (!hasStaging_ || staging_.rowCount == 0) return true;
    if (opts_.maxPendingChunks > 0 && pending_.size() >= opts_.maxPendingChunks) {
        if (opts_.dropOnOverflow) {
            droppedRows_ += staging_.aliveCount;
            initStagingChunk();
            return false;
        }
        // Without dropOnOverflow, pop oldest pending chunk cleanly to preserve progress bound.
        droppedRows_ += pending_.front().aliveCount;
        pending_.pop_front();
    }
    rowsPublished_ += staging_.aliveCount;
    ++chunksPublished_;
    pending_.push_back(std::move(staging_));
    initStagingChunk();
    return true;
}

bool StreamIngestor::pushRow(std::span<const ScalarValue> values) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!hasStaging_) initStagingChunk();
    if (staging_.rowCount >= kChunkRows) {
        if (!enqueueFinishedStagingLocked() && opts_.dropOnOverflow) {
            ++droppedRows_;
            return false;
        }
    }
    const uint32_t r = staging_.rowCount++;
    staging_.setAlive(r, true);
    for (size_t c = 0; c < schema_.size(); ++c) {
        if (c < values.size() && !values[c].isNull) {
            staging_.columns[c]->writeCell(r, values[c], dict_.get());
        } else {
            staging_.columns[c]->setNull(r, true);
        }
    }
    ++rowsPushed_;
    if (staging_.rowCount >= kChunkRows) {
        enqueueFinishedStagingLocked();
    }
    return true;
}

size_t StreamIngestor::pushTypedBatch(uint32_t count, const void* const* colData) {
    if (count == 0) return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!hasStaging_) initStagingChunk();

    uint32_t offset = 0;
    size_t accepted = 0;
    const size_t nCols = schema_.size();
    while (offset < count) {
        if (staging_.rowCount >= kChunkRows) {
            if (!enqueueFinishedStagingLocked() && opts_.dropOnOverflow) {
                droppedRows_ += (count - offset);
                break;
            }
        }
        const uint32_t avail = kChunkRows - staging_.rowCount;
        const uint32_t take = std::min(avail, count - offset);
        const uint32_t startRow = staging_.rowCount;

        for (size_t c = 0; c < nCols; ++c) {
            const ColType t = schema_.columns[c].type;
            const void* src = colData ? colData[c] : nullptr;
            auto& colPtr = staging_.columns[c];
            if (src && colTypeHasTypedArray(t)) {
                const size_t es = colTypeElemSize(t);
                const uint8_t* srcBytes =
                    static_cast<const uint8_t*>(src) + static_cast<size_t>(offset) * es;
                std::memcpy(colPtr->rawData() + static_cast<size_t>(startRow) * es,
                            srcBytes, static_cast<size_t>(take) * es);
            } else {
                for (uint32_t i = 0; i < take; ++i) colPtr->setNull(startRow + i, true);
            }
        }
        for (uint32_t i = 0; i < take; ++i) staging_.setAlive(startRow + i, true);
        staging_.rowCount += take;
        rowsPushed_ += take;
        accepted += take;
        offset += take;
        if (staging_.rowCount >= kChunkRows) {
            enqueueFinishedStagingLocked();
        }
    }
    return accepted;
}

bool StreamIngestor::pushZeroCopyChunk(uint32_t rowCount,
                                       std::span<const Table::ZeroCopyColumnRef> cols) {
    if (rowCount > kChunkRows || cols.size() != schema_.size()) return false;
    TableChunk ch;
    ch.rowCount = rowCount;
    ch.columns.reserve(cols.size());
    for (size_t c = 0; c < cols.size(); ++c) {
        const ColType t = schema_.columns[c].type;
        const size_t minBytes = static_cast<size_t>(rowCount) * colTypeElemSize(t);
        if (!cols[c].owner || (rowCount > 0 && (!cols[c].fixedData || cols[c].fixedBytes < minBytes))) {
            return false;
        }
        ch.columns.push_back(ColumnChunk::createMapped(
            t, cols[c].fixedData, cols[c].fixedBytes,
            cols[c].strArena, cols[c].strArenaBytes,
            cols[c].owner, cols[c].nullWords));
    }
    for (uint32_t r = 0; r < rowCount; ++r) ch.setAlive(r, true);

    std::lock_guard<std::mutex> lock(mutex_);
    if (hasStaging_ && staging_.rowCount > 0) enqueueFinishedStagingLocked();
    if (opts_.maxPendingChunks > 0 && pending_.size() >= opts_.maxPendingChunks) {
        if (opts_.dropOnOverflow) {
            droppedRows_ += rowCount;
            return false;
        }
        droppedRows_ += pending_.front().aliveCount;
        pending_.pop_front();
    }
    rowsPushed_ += rowCount;
    rowsPublished_ += rowCount;
    ++chunksPublished_;
    pending_.push_back(std::move(ch));
    return true;
}

void StreamIngestor::flush() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (hasStaging_ && staging_.rowCount > 0) {
        enqueueFinishedStagingLocked();
    }
}

size_t StreamIngestor::drain(Table& targetTable) {
    std::deque<TableChunk> local;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (hasStaging_ && staging_.rowCount > 0) {
            enqueueFinishedStagingLocked();
        }
        local.swap(pending_);
    }

    targetTable.setSharedDict(dict_);
    size_t rowsMoved = 0;
    for (auto& ch : local) {
        const uint32_t alive = ch.aliveCount;
        if (targetTable.appendChunkDirect(std::move(ch))) {
            rowsMoved += alive;
        }
    }
    if (opts_.maxChunks > 0 && targetTable.chunkCount() > opts_.maxChunks) {
        const size_t excess = targetTable.chunkCount() - opts_.maxChunks;
        const size_t evicted = targetTable.evictOldestChunks(excess);
        std::lock_guard<std::mutex> lock(mutex_);
        chunksEvicted_ += evicted;
    }
    return rowsMoved;
}

std::shared_ptr<const TableSnapshot> StreamIngestor::drainAndSnapshot(Table& targetTable) {
    (void)drain(targetTable);
    return targetTable.snapshot();
}

StreamStats StreamIngestor::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    StreamStats st;
    st.rowsPushed = rowsPushed_;
    st.rowsPublished = rowsPublished_;
    st.chunksPublished = chunksPublished_;
    st.chunksEvicted = chunksEvicted_;
    st.droppedRows = droppedRows_;
    st.pendingChunks = pending_.size();
    return st;
}

size_t packDtypeSize(PackDtype dt) noexcept {
    switch (dt) {
        case PackDtype::F32: return 4;
        case PackDtype::F64: return 8;
        case PackDtype::I32: return 4;
        case PackDtype::U32: return 4;
    }
    return 4;
}

size_t computePackedBytes(const PackSpec& spec, size_t rowCount, size_t* outStride) {
    uint32_t cursor = 0;
    uint32_t maxEnd = 0;
    for (const auto& f : spec.fields) {
        const uint32_t sz = static_cast<uint32_t>(packDtypeSize(f.dtype));
        const uint32_t off = (f.byteOffset != UINT32_MAX) ? f.byteOffset : cursor;
        cursor = off + sz;
        maxEnd = std::max(maxEnd, off + sz);
    }
    size_t stride = (spec.layout == PackLayout::AoS)
                          ? ((spec.aosStrideBytes > 0) ? std::max<size_t>(spec.aosStrideBytes, maxEnd)
                                                       : static_cast<size_t>(maxEnd))
                          : static_cast<size_t>(maxEnd);
    if (outStride) *outStride = stride;
    if (spec.layout == PackLayout::AoS) {
        return rowCount * stride;
    }
    size_t total = 0;
    for (const auto& f : spec.fields) {
        total += rowCount * packDtypeSize(f.dtype);
    }
    return total;
}

PackResult packSnapshotInto(const TableSnapshot& snap, const PackSpec& spec,
                            void* dst, size_t dstBytes) {
    PackResult res;
    std::vector<size_t> colIndices;
    std::vector<uint32_t> offsets;
    size_t stride = 0;
    if (!resolvePackSpec(snap, spec, colIndices, offsets, stride, res.error)) {
        res.ok = false;
        return res;
    }
    res.strideBytes = stride;

    const size_t nRows = snap.rowCount();
    if (nRows == 0) return res;
    if (!dst) {
        res.ok = false;
        res.error = "null destination buffer";
        return res;
    }

    const size_t needed = (spec.layout == PackLayout::AoS)
                              ? nRows * stride
                              : computePackedBytes(spec, nRows);
    if (dstBytes < needed) {
        res.ok = false;
        res.error = "destination buffer too small for snapshot";
        return res;
    }

    uint8_t* base = static_cast<uint8_t*>(dst);
    const size_t nFields = spec.fields.size();
    if (spec.layout == PackLayout::AoS) {
        size_t outRow = 0;
        for (const auto& fc : snap.chunks) {
            if (fc.aliveCount == 0 || fc.rowCount == 0) continue;
            packChunkRowsAoS(fc, colIndices, spec.fields, offsets, stride, base, outRow);
            ++res.chunksTouched;
        }
        res.rowsPacked = outRow;
        res.bytesWritten = outRow * stride;
    } else {
        std::vector<uint8_t*> fieldBases(nFields);
        size_t byteCursor = 0;
        for (size_t fi = 0; fi < nFields; ++fi) {
            fieldBases[fi] = base + byteCursor;
            byteCursor += nRows * packDtypeSize(spec.fields[fi].dtype);
        }
        size_t outRow = 0;
        for (const auto& fc : snap.chunks) {
            if (fc.aliveCount == 0 || fc.rowCount == 0) continue;
            for (uint32_t r = 0; r < fc.rowCount; ++r) {
                if (!fc.isAlive(r)) continue;
                for (size_t fi = 0; fi < nFields; ++fi) {
                    const size_t es = packDtypeSize(spec.fields[fi].dtype);
                    double val = readColAsDouble(*fc.columns[colIndices[fi]], r);
                    val = val * spec.fields[fi].scale + spec.fields[fi].bias;
                    writePackedScalar(fieldBases[fi] + outRow * es, spec.fields[fi].dtype, val);
                }
                ++outRow;
            }
            ++res.chunksTouched;
        }
        res.rowsPacked = outRow;
        res.bytesWritten = byteCursor;
    }
    return res;
}

PackResult packSelectionInto(const TableSnapshot& snap, std::span<const RowLoc> rows,
                             const PackSpec& spec, void* dst, size_t dstBytes) {
    PackResult res;
    std::vector<size_t> colIndices;
    std::vector<uint32_t> offsets;
    size_t stride = 0;
    if (!resolvePackSpec(snap, spec, colIndices, offsets, stride, res.error)) {
        res.ok = false;
        return res;
    }
    res.strideBytes = stride;

    const size_t nRows = rows.size();
    if (nRows == 0) return res;
    if (!dst) {
        res.ok = false;
        res.error = "null destination buffer";
        return res;
    }
    const size_t needed = (spec.layout == PackLayout::AoS)
                              ? nRows * stride
                              : computePackedBytes(spec, nRows);
    if (dstBytes < needed) {
        res.ok = false;
        res.error = "destination buffer too small for selection";
        return res;
    }

    uint8_t* base = static_cast<uint8_t*>(dst);
    const size_t nFields = spec.fields.size();
    if (spec.layout == PackLayout::AoS) {
        for (size_t i = 0; i < nRows; ++i) {
            const RowLoc loc = rows[i];
            if (loc.chunkIdx >= snap.chunks.size() || !snap.chunks[loc.chunkIdx].isAlive(loc.rowIdx)) {
                res.ok = false;
                res.error = "selection contains invalid RowLoc";
                return res;
            }
            uint8_t* rowDst = base + i * stride;
            const auto& fc = snap.chunks[loc.chunkIdx];
            for (size_t fi = 0; fi < nFields; ++fi) {
                double val = readColAsDouble(*fc.columns[colIndices[fi]], loc.rowIdx);
                val = val * spec.fields[fi].scale + spec.fields[fi].bias;
                writePackedScalar(rowDst + offsets[fi], spec.fields[fi].dtype, val);
            }
        }
        res.rowsPacked = nRows;
        res.bytesWritten = nRows * stride;
    } else {
        std::vector<uint8_t*> fieldBases(nFields);
        size_t byteCursor = 0;
        for (size_t fi = 0; fi < nFields; ++fi) {
            fieldBases[fi] = base + byteCursor;
            byteCursor += nRows * packDtypeSize(spec.fields[fi].dtype);
        }
        for (size_t i = 0; i < nRows; ++i) {
            const RowLoc loc = rows[i];
            if (loc.chunkIdx >= snap.chunks.size() || !snap.chunks[loc.chunkIdx].isAlive(loc.rowIdx)) {
                res.ok = false;
                res.error = "selection contains invalid RowLoc";
                return res;
            }
            const auto& fc = snap.chunks[loc.chunkIdx];
            for (size_t fi = 0; fi < nFields; ++fi) {
                const size_t es = packDtypeSize(spec.fields[fi].dtype);
                double val = readColAsDouble(*fc.columns[colIndices[fi]], loc.rowIdx);
                val = val * spec.fields[fi].scale + spec.fields[fi].bias;
                writePackedScalar(fieldBases[fi] + i * es, spec.fields[fi].dtype, val);
            }
        }
        res.rowsPacked = nRows;
        res.bytesWritten = byteCursor;
    }
    res.chunksTouched = nRows > 0 ? 1 : 0;
    return res;
}

PackResult packDirtyChunksInto(const TableSnapshot& snap, uint64_t sinceVersion,
                               const PackSpec& spec, void* dst, size_t dstBytes) {
    PackResult res;
    if (spec.layout != PackLayout::AoS) {
        res.ok = false;
        res.error = "packDirtyChunksInto supports AoS layout only";
        return res;
    }
    std::vector<size_t> colIndices;
    std::vector<uint32_t> offsets;
    size_t stride = 0;
    if (!resolvePackSpec(snap, spec, colIndices, offsets, stride, res.error)) {
        res.ok = false;
        return res;
    }
    res.strideBytes = stride;
    const size_t totalAlive = snap.rowCount();
    if (totalAlive == 0) return res;
    if (!dst || dstBytes < totalAlive * stride) {
        res.ok = false;
        res.error = "destination buffer missing or too small";
        return res;
    }

    uint8_t* base = static_cast<uint8_t*>(dst);
    size_t chunkStartRow = 0;
    for (const auto& fc : snap.chunks) {
        if (fc.aliveCount == 0 || fc.rowCount == 0) continue;
        if (fc.dirtyVersion > sinceVersion) {
            size_t outRow = chunkStartRow;
            packChunkRowsAoS(fc, colIndices, spec.fields, offsets, stride, base, outRow);
            res.rowsPacked += fc.aliveCount;
            res.bytesWritten += static_cast<size_t>(fc.aliveCount) * stride;
            ++res.chunksTouched;
        }
        chunkStartRow += fc.aliveCount;
    }
    return res;
}

PackResult packChunkInto(const TableSnapshot& snap, size_t chunkIdx,
                         const PackSpec& spec, void* dst, size_t dstBytes) {
    PackResult res;
    if (spec.layout != PackLayout::AoS) {
        res.ok = false;
        res.error = "packChunkInto supports AoS layout only";
        return res;
    }
    if (chunkIdx >= snap.chunks.size()) {
        res.ok = false;
        res.error = "chunkIdx out of bounds";
        return res;
    }
    std::vector<size_t> colIndices;
    std::vector<uint32_t> offsets;
    size_t stride = 0;
    if (!resolvePackSpec(snap, spec, colIndices, offsets, stride, res.error)) {
        res.ok = false;
        return res;
    }
    res.strideBytes = stride;
    const auto& fc = snap.chunks[chunkIdx];
    if (fc.aliveCount == 0 || fc.rowCount == 0) return res;
    const size_t needed = static_cast<size_t>(fc.aliveCount) * stride;
    if (!dst || dstBytes < needed) {
        res.ok = false;
        res.error = "destination buffer missing or too small for chunk";
        return res;
    }
    size_t outRow = 0;
    packChunkRowsAoS(fc, colIndices, spec.fields, offsets, stride, static_cast<uint8_t*>(dst), outRow);
    res.rowsPacked = outRow;
    res.bytesWritten = outRow * stride;
    res.chunksTouched = 1;
    return res;
}

}  // namespace brotable
