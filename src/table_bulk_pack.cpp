#include "brotable/table.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace brotable {

namespace {

inline float readNumericAsF32(const ColumnChunk& col, uint32_t row, float nullFill) noexcept {
    if (col.hasNulls() && col.isNull(row)) return nullFill;
    switch (col.type()) {
        case ColType::F32: return col.as<float>()[row];
        case ColType::F64: return static_cast<float>(col.as<double>()[row]);
        case ColType::I32: return static_cast<float>(col.as<int32_t>()[row]);
        case ColType::U32: return static_cast<float>(col.as<uint32_t>()[row]);
        case ColType::I64: return static_cast<float>(col.as<int64_t>()[row]);
        case ColType::U64: return static_cast<float>(col.as<uint64_t>()[row]);
        case ColType::Bool: return col.as<uint8_t>()[row] ? 1.0f : 0.0f;
        case ColType::Dict: return static_cast<float>(col.as<uint32_t>()[row]);
        case ColType::String: return nullFill;
    }
    return nullFill;
}

inline int32_t readNumericAsI32(const ColumnChunk& col, uint32_t row, int32_t nullFill) noexcept {
    if (col.hasNulls() && col.isNull(row)) return nullFill;
    switch (col.type()) {
        case ColType::I32: return col.as<int32_t>()[row];
        case ColType::U32: return static_cast<int32_t>(col.as<uint32_t>()[row]);
        case ColType::I64: return static_cast<int32_t>(col.as<int64_t>()[row]);
        case ColType::U64: return static_cast<int32_t>(col.as<uint64_t>()[row]);
        case ColType::F32: return static_cast<int32_t>(col.as<float>()[row]);
        case ColType::F64: return static_cast<int32_t>(col.as<double>()[row]);
        case ColType::Bool: return col.as<uint8_t>()[row] ? 1 : 0;
        case ColType::Dict: return static_cast<int32_t>(col.as<uint32_t>()[row]);
        case ColType::String: return nullFill;
    }
    return nullFill;
}

template <typename SrcT>
void scatterDenseColumnToF32(const SrcT* __restrict src, float* __restrict dst,
                             uint32_t count, size_t colOffset, size_t stride) noexcept {
    if (stride == 1 && std::is_same_v<SrcT, float>) {
        std::memcpy(dst, src, static_cast<size_t>(count) * sizeof(float));
        return;
    }
    float* out = dst + colOffset;
    for (uint32_t r = 0; r < count; ++r) {
        out[static_cast<size_t>(r) * stride] = static_cast<float>(src[r]);
    }
}

template <typename SrcT>
void scatterDenseColumnToI32(const SrcT* __restrict src, int32_t* __restrict dst,
                             uint32_t count, size_t colOffset, size_t stride) noexcept {
    if (stride == 1 && std::is_same_v<SrcT, int32_t>) {
        std::memcpy(dst, src, static_cast<size_t>(count) * sizeof(int32_t));
        return;
    }
    int32_t* out = dst + colOffset;
    for (uint32_t r = 0; r < count; ++r) {
        out[static_cast<size_t>(r) * stride] = static_cast<int32_t>(src[r]);
    }
}

void packDenseChunkColF32(const ColumnChunk& col, uint32_t count, float* dst,
                          size_t colOffset, size_t stride, float nullFill) noexcept {
    if (col.hasNulls()) {
        float* out = dst + colOffset;
        for (uint32_t r = 0; r < count; ++r) {
            out[static_cast<size_t>(r) * stride] = readNumericAsF32(col, r, nullFill);
        }
        return;
    }
    switch (col.type()) {
        case ColType::F32: scatterDenseColumnToF32(col.as<float>(), dst, count, colOffset, stride); break;
        case ColType::F64: scatterDenseColumnToF32(col.as<double>(), dst, count, colOffset, stride); break;
        case ColType::I32: scatterDenseColumnToF32(col.as<int32_t>(), dst, count, colOffset, stride); break;
        case ColType::U32: scatterDenseColumnToF32(col.as<uint32_t>(), dst, count, colOffset, stride); break;
        case ColType::I64: scatterDenseColumnToF32(col.as<int64_t>(), dst, count, colOffset, stride); break;
        case ColType::U64: scatterDenseColumnToF32(col.as<uint64_t>(), dst, count, colOffset, stride); break;
        case ColType::Bool: {
            const uint8_t* src = col.as<uint8_t>();
            float* out = dst + colOffset;
            for (uint32_t r = 0; r < count; ++r) {
                out[static_cast<size_t>(r) * stride] = src[r] ? 1.0f : 0.0f;
            }
            break;
        }
        case ColType::Dict: scatterDenseColumnToF32(col.as<uint32_t>(), dst, count, colOffset, stride); break;
        case ColType::String: {
            float* out = dst + colOffset;
            for (uint32_t r = 0; r < count; ++r) out[static_cast<size_t>(r) * stride] = nullFill;
            break;
        }
    }
}

void packDenseChunkColI32(const ColumnChunk& col, uint32_t count, int32_t* dst,
                          size_t colOffset, size_t stride, int32_t nullFill) noexcept {
    if (col.hasNulls()) {
        int32_t* out = dst + colOffset;
        for (uint32_t r = 0; r < count; ++r) {
            out[static_cast<size_t>(r) * stride] = readNumericAsI32(col, r, nullFill);
        }
        return;
    }
    switch (col.type()) {
        case ColType::I32: scatterDenseColumnToI32(col.as<int32_t>(), dst, count, colOffset, stride); break;
        case ColType::U32: scatterDenseColumnToI32(col.as<uint32_t>(), dst, count, colOffset, stride); break;
        case ColType::I64: scatterDenseColumnToI32(col.as<int64_t>(), dst, count, colOffset, stride); break;
        case ColType::U64: scatterDenseColumnToI32(col.as<uint64_t>(), dst, count, colOffset, stride); break;
        case ColType::F32: scatterDenseColumnToI32(col.as<float>(), dst, count, colOffset, stride); break;
        case ColType::F64: scatterDenseColumnToI32(col.as<double>(), dst, count, colOffset, stride); break;
        case ColType::Bool: {
            const uint8_t* src = col.as<uint8_t>();
            int32_t* out = dst + colOffset;
            for (uint32_t r = 0; r < count; ++r) {
                out[static_cast<size_t>(r) * stride] = src[r] ? 1 : 0;
            }
            break;
        }
        case ColType::Dict: scatterDenseColumnToI32(col.as<uint32_t>(), dst, count, colOffset, stride); break;
        case ColType::String: {
            int32_t* out = dst + colOffset;
            for (uint32_t r = 0; r < count; ++r) out[static_cast<size_t>(r) * stride] = nullFill;
            break;
        }
    }
}

template <typename DstT>
void gatherF32ToDenseColumn(const float* __restrict src, DstT* __restrict dst,
                            uint32_t count, size_t colOffset, size_t stride) noexcept {
    if (stride == 1 && std::is_same_v<DstT, float>) {
        std::memcpy(dst, src, static_cast<size_t>(count) * sizeof(float));
        return;
    }
    const float* in = src + colOffset;
    for (uint32_t r = 0; r < count; ++r) {
        dst[r] = static_cast<DstT>(in[static_cast<size_t>(r) * stride]);
    }
}

void writeF32Cell(ColumnChunk& col, uint32_t row, float val) noexcept {
    if (col.hasNulls()) col.setNull(row, false);
    switch (col.type()) {
        case ColType::F32: col.as<float>()[row] = val; break;
        case ColType::F64: col.as<double>()[row] = static_cast<double>(val); break;
        case ColType::I32: col.as<int32_t>()[row] = static_cast<int32_t>(std::llround(val)); break;
        case ColType::U32: col.as<uint32_t>()[row] = val > 0.0f ? static_cast<uint32_t>(std::llround(val)) : 0u; break;
        case ColType::I64: col.as<int64_t>()[row] = static_cast<int64_t>(std::llround(val)); break;
        case ColType::U64: col.as<uint64_t>()[row] = val > 0.0f ? static_cast<uint64_t>(std::llround(val)) : 0ull; break;
        case ColType::Bool: col.as<uint8_t>()[row] = val != 0.0f ? 1u : 0u; break;
        case ColType::Dict: col.as<uint32_t>()[row] = val > 0.0f ? static_cast<uint32_t>(std::llround(val)) : 0u; break;
        case ColType::String: break;
    }
}

void unpackDenseChunkColF32(ColumnChunk& col, uint32_t count, const float* src,
                            size_t colOffset, size_t stride) noexcept {
    if (col.hasNulls()) {
        for (uint32_t r = 0; r < count; ++r) col.setNull(r, false);
    }
    switch (col.type()) {
        case ColType::F32: gatherF32ToDenseColumn(src, col.as<float>(), count, colOffset, stride); break;
        case ColType::F64: gatherF32ToDenseColumn(src, col.as<double>(), count, colOffset, stride); break;
        case ColType::I32: {
            int32_t* dst = col.as<int32_t>();
            const float* in = src + colOffset;
            for (uint32_t r = 0; r < count; ++r) {
                dst[r] = static_cast<int32_t>(std::llround(in[static_cast<size_t>(r) * stride]));
            }
            break;
        }
        case ColType::U32: {
            uint32_t* dst = col.as<uint32_t>();
            const float* in = src + colOffset;
            for (uint32_t r = 0; r < count; ++r) {
                const float v = in[static_cast<size_t>(r) * stride];
                dst[r] = v > 0.0f ? static_cast<uint32_t>(std::llround(v)) : 0u;
            }
            break;
        }
        case ColType::I64: {
            int64_t* dst = col.as<int64_t>();
            const float* in = src + colOffset;
            for (uint32_t r = 0; r < count; ++r) {
                dst[r] = static_cast<int64_t>(std::llround(in[static_cast<size_t>(r) * stride]));
            }
            break;
        }
        case ColType::U64: {
            uint64_t* dst = col.as<uint64_t>();
            const float* in = src + colOffset;
            for (uint32_t r = 0; r < count; ++r) {
                const float v = in[static_cast<size_t>(r) * stride];
                dst[r] = v > 0.0f ? static_cast<uint64_t>(std::llround(v)) : 0ull;
            }
            break;
        }
        case ColType::Bool: {
            uint8_t* dst = col.as<uint8_t>();
            const float* in = src + colOffset;
            for (uint32_t r = 0; r < count; ++r) {
                dst[r] = in[static_cast<size_t>(r) * stride] != 0.0f ? 1u : 0u;
            }
            break;
        }
        case ColType::Dict: {
            uint32_t* dst = col.as<uint32_t>();
            const float* in = src + colOffset;
            for (uint32_t r = 0; r < count; ++r) {
                const float v = in[static_cast<size_t>(r) * stride];
                dst[r] = v > 0.0f ? static_cast<uint32_t>(std::llround(v)) : 0u;
            }
            break;
        }
        case ColType::String:
            break;
    }
}

}  // namespace

size_t packSnapshotColumnsF32(const TableSnapshot& snap,
                              std::span<const size_t> colIndices,
                              float* outRowMajor,
                              size_t maxRows,
                              float nullFill) {
    const size_t nCols = colIndices.size();
    if (!outRowMajor || nCols == 0 || maxRows == 0) return 0;
    for (size_t c : colIndices) {
        if (c >= snap.schema.size()) return 0;
    }

    size_t outRow = 0;
    for (const auto& fc : snap.chunks) {
        if (outRow >= maxRows) break;
        if (fc.aliveCount == 0 || fc.rowCount == 0) continue;

        const size_t rem = maxRows - outRow;
        if (fc.allAlive()) {
            const uint32_t take = static_cast<uint32_t>(std::min<size_t>(fc.rowCount, rem));
            float* base = outRowMajor + outRow * nCols;
            for (size_t k = 0; k < nCols; ++k) {
                packDenseChunkColF32(*fc.columns[colIndices[k]], take, base, k, nCols, nullFill);
            }
            outRow += take;
            continue;
        }

        // Tombstone-aware bit-scan using 64-bit word countr_zero.
        const uint32_t nWords = (fc.rowCount + 63u) >> 6;
        for (uint32_t w = 0; w < nWords && outRow < maxRows; ++w) {
            uint64_t word = fc.aliveWords[w];
            while (word != 0 && outRow < maxRows) {
                const uint32_t bit = static_cast<uint32_t>(std::countr_zero(word));
                word &= (word - 1ULL);
                const uint32_t r = (w << 6) + bit;
                if (r >= fc.rowCount) break;
                float* dst = outRowMajor + outRow * nCols;
                for (size_t k = 0; k < nCols; ++k) {
                    dst[k] = readNumericAsF32(*fc.columns[colIndices[k]], r, nullFill);
                }
                ++outRow;
            }
        }
    }
    return outRow;
}

size_t packSnapshotColumnsI32(const TableSnapshot& snap,
                              std::span<const size_t> colIndices,
                              int32_t* outRowMajor,
                              size_t maxRows,
                              int32_t nullFill) {
    const size_t nCols = colIndices.size();
    if (!outRowMajor || nCols == 0 || maxRows == 0) return 0;
    for (size_t c : colIndices) {
        if (c >= snap.schema.size()) return 0;
    }

    size_t outRow = 0;
    for (const auto& fc : snap.chunks) {
        if (outRow >= maxRows) break;
        if (fc.aliveCount == 0 || fc.rowCount == 0) continue;

        const size_t rem = maxRows - outRow;
        if (fc.allAlive()) {
            const uint32_t take = static_cast<uint32_t>(std::min<size_t>(fc.rowCount, rem));
            int32_t* base = outRowMajor + outRow * nCols;
            for (size_t k = 0; k < nCols; ++k) {
                packDenseChunkColI32(*fc.columns[colIndices[k]], take, base, k, nCols, nullFill);
            }
            outRow += take;
            continue;
        }

        const uint32_t nWords = (fc.rowCount + 63u) >> 6;
        for (uint32_t w = 0; w < nWords && outRow < maxRows; ++w) {
            uint64_t word = fc.aliveWords[w];
            while (word != 0 && outRow < maxRows) {
                const uint32_t bit = static_cast<uint32_t>(std::countr_zero(word));
                word &= (word - 1ULL);
                const uint32_t r = (w << 6) + bit;
                if (r >= fc.rowCount) break;
                int32_t* dst = outRowMajor + outRow * nCols;
                for (size_t k = 0; k < nCols; ++k) {
                    dst[k] = readNumericAsI32(*fc.columns[colIndices[k]], r, nullFill);
                }
                ++outRow;
            }
        }
    }
    return outRow;
}

size_t unpackTableColumnsF32(Table& table,
                             std::span<const size_t> colIndices,
                             const float* inRowMajor,
                             size_t rowCount,
                             size_t strideFloats) {
    const size_t nCols = colIndices.size();
    if (!inRowMajor || nCols == 0 || rowCount == 0) return 0;
    const size_t stride = strideFloats == 0 ? nCols : strideFloats;
    if (stride < nCols) return 0;
    for (size_t c : colIndices) {
        if (c >= table.columnCount()) return 0;
    }

    size_t inRow = 0;
    const size_t nChunks = table.chunkCount();
    for (size_t ci = 0; ci < nChunks && inRow < rowCount; ++ci) {
        if (table.chunk(ci).aliveCount == 0 || table.chunk(ci).rowCount == 0) continue;
        table.ensureChunkUnique(ci);
        TableChunk& ch = table.chunkMut(ci);
        const size_t rem = rowCount - inRow;

        if (ch.allAlive()) {
            const uint32_t take = static_cast<uint32_t>(std::min<size_t>(ch.rowCount, rem));
            const float* base = inRowMajor + inRow * stride;
            for (size_t k = 0; k < nCols; ++k) {
                unpackDenseChunkColF32(*ch.mutableColumn(colIndices[k]), take, base, k, stride);
            }
            inRow += take;
            table.markChunkDirty(ci);
            continue;
        }

        const uint32_t nWords = (ch.rowCount + 63u) >> 6;
        for (uint32_t w = 0; w < nWords && inRow < rowCount; ++w) {
            uint64_t word = ch.aliveWords[w];
            while (word != 0 && inRow < rowCount) {
                const uint32_t bit = static_cast<uint32_t>(std::countr_zero(word));
                word &= (word - 1ULL);
                const uint32_t r = (w << 6) + bit;
                if (r >= ch.rowCount) break;
                const float* src = inRowMajor + inRow * stride;
                for (size_t k = 0; k < nCols; ++k) {
                    writeF32Cell(*ch.mutableColumn(colIndices[k]), r, src[k]);
                }
                ++inRow;
            }
        }
        table.markChunkDirty(ci);
    }

    if (inRow > 0) {
        for (size_t c : colIndices) {
            table.notifyColumnUpdated(c);
        }
    }
    return inRow;
}

}  // namespace brotable
