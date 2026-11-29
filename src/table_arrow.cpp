#include "brotable/table_arrow.h"

#include "brotable/table_chunk.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace brotable {
namespace {

const char* colTypeToArrowFormat(ColType t) {
    switch (t) {
        case ColType::I32: return "i";
        case ColType::U32: return "I";
        case ColType::I64: return "l";
        case ColType::U64: return "L";
        case ColType::F32: return "f";
        case ColType::F64: return "g";
        case ColType::Bool: return "b";
        case ColType::Dict: return "I";
        case ColType::String: return "u";
    }
    return "i";
}

bool arrowFormatToColType(const char* fmt, bool hasDict, ColType& out) {
    if (!fmt) return false;
    if (hasDict && (std::strcmp(fmt, "i") == 0 || std::strcmp(fmt, "I") == 0 ||
                    std::strcmp(fmt, "c") == 0 || std::strcmp(fmt, "C") == 0 ||
                    std::strcmp(fmt, "s") == 0 || std::strcmp(fmt, "S") == 0)) {
        out = ColType::Dict;
        return true;
    }
    if (std::strcmp(fmt, "i") == 0) { out = ColType::I32; return true; }
    if (std::strcmp(fmt, "I") == 0) { out = ColType::U32; return true; }
    if (std::strcmp(fmt, "l") == 0) { out = ColType::I64; return true; }
    if (std::strcmp(fmt, "L") == 0) { out = ColType::U64; return true; }
    if (std::strcmp(fmt, "f") == 0) { out = ColType::F32; return true; }
    if (std::strcmp(fmt, "g") == 0) { out = ColType::F64; return true; }
    if (std::strcmp(fmt, "b") == 0) { out = ColType::Bool; return true; }
    if (std::strcmp(fmt, "u") == 0 || std::strcmp(fmt, "U") == 0) { out = ColType::String; return true; }
    return false;
}

bool isNumericZeroCopyType(ColType t) {
    return t == ColType::I32 || t == ColType::U32 || t == ColType::I64 ||
           t == ColType::U64 || t == ColType::F32 || t == ColType::F64;
}

// ── Schema Release Helpers ──────────────────────────────────────────────────

struct SchemaNodeState {
    std::string name;
    std::string format;
    std::vector<ArrowSchema*> children;
};

void releaseArrowSchema(ArrowSchema* s) {
    if (!s || !s->release) return;
    if (s->children) {
        for (int64_t i = 0; i < s->n_children; ++i) {
            if (s->children[i]) {
                if (s->children[i]->release) s->children[i]->release(s->children[i]);
                delete s->children[i];
            }
        }
    }
    if (s->dictionary) {
        if (s->dictionary->release) s->dictionary->release(s->dictionary);
        delete s->dictionary;
    }
    delete static_cast<SchemaNodeState*>(s->private_data);
    std::memset(s, 0, sizeof(*s));
}

ArrowSchema* makeLeafSchema(std::string name, std::string format, int64_t flags) {
    auto* state = new SchemaNodeState{std::move(name), std::move(format), {}};
    auto* s = new ArrowSchema{};
    s->format = state->format.c_str();
    s->name = state->name.c_str();
    s->flags = flags;
    s->release = &releaseArrowSchema;
    s->private_data = state;
    return s;
}

bool buildStructSchema(const Schema& schema, ArrowSchema* out, std::string* outError) {
    if (!out) {
        if (outError) *outError = "null ArrowSchema pointer";
        return false;
    }
    std::memset(out, 0, sizeof(*out));
    auto* state = new SchemaNodeState{"", "+s", {}};
    state->children.reserve(schema.size());
    for (size_t c = 0; c < schema.size(); ++c) {
        const auto& col = schema.columns[c];
        ArrowSchema* child = makeLeafSchema(col.name, colTypeToArrowFormat(col.type), ARROW_FLAG_NULLABLE);
        if (col.type == ColType::Dict) {
            child->dictionary = makeLeafSchema("", "u", ARROW_FLAG_NULLABLE);
        }
        state->children.push_back(child);
    }
    out->format = state->format.c_str();
    out->name = state->name.c_str();
    out->n_children = static_cast<int64_t>(state->children.size());
    out->children = state->children.empty() ? nullptr : state->children.data();
    out->release = &releaseArrowSchema;
    out->private_data = state;
    return true;
}

// ── Array Release Helpers ───────────────────────────────────────────────────

struct ArrayNodeState {
    std::shared_ptr<const ColumnChunk> pinnedChunk;
    std::shared_ptr<const StringDictionary> pinnedDict;
    std::vector<uint8_t> validity;
    std::vector<uint8_t> data;
    std::vector<int32_t> offsets;
    std::vector<const void*> buffers;
    std::vector<ArrowArray*> children;
};

void releaseArrowArray(ArrowArray* a) {
    if (!a || !a->release) return;
    if (a->children) {
        for (int64_t i = 0; i < a->n_children; ++i) {
            if (a->children[i]) {
                if (a->children[i]->release) a->children[i]->release(a->children[i]);
                delete a->children[i];
            }
        }
    }
    if (a->dictionary) {
        if (a->dictionary->release) a->dictionary->release(a->dictionary);
        delete a->dictionary;
    }
    delete static_cast<ArrayNodeState*>(a->private_data);
    std::memset(a, 0, sizeof(*a));
}

ArrowArray* exportDictValuesArray(const std::shared_ptr<StringDictionary>& dict) {
    auto* state = new ArrayNodeState{};
    state->pinnedDict = dict;
    const size_t n = dict ? dict->size() : 0;
    state->offsets.resize(n + 1, 0);
    size_t totalBytes = 0;
    for (size_t i = 0; i < n; ++i) {
        totalBytes += dict->get(static_cast<uint32_t>(i)).size();
        state->offsets[i + 1] = static_cast<int32_t>(totalBytes);
    }
    state->data.resize(totalBytes);
    size_t pos = 0;
    for (size_t i = 0; i < n; ++i) {
        std::string s = dict->get(static_cast<uint32_t>(i));
        if (!s.empty()) {
            std::memcpy(state->data.data() + pos, s.data(), s.size());
            pos += s.size();
        }
    }
    state->buffers = {nullptr, state->offsets.data(), state->data.data()};

    auto* a = new ArrowArray{};
    a->length = static_cast<int64_t>(n);
    a->null_count = 0;
    a->n_buffers = 3;
    a->buffers = state->buffers.data();
    a->release = &releaseArrowArray;
    a->private_data = state;
    return a;
}

ArrowArray* exportColumnArray(const TableSnapshot::FrozenChunk& fc,
                              size_t colIdx,
                              ColType colType,
                              const std::shared_ptr<StringDictionary>& dict) {
    const auto& col = fc.columns[colIdx];
    const uint32_t aliveN = fc.aliveCount;
    const bool denseAlive = fc.allAlive();

    auto* state = new ArrayNodeState{};
    auto* a = new ArrowArray{};
    a->length = static_cast<int64_t>(aliveN);

    // Build validity bitmap only if nulls are actually present in alive rows.
    const uint64_t* nw = col->nullWordsData();
    int64_t nullCount = 0;
    if (nw) {
        state->validity.assign((aliveN + 7) / 8, 0);
        uint32_t outRow = 0;
        for (uint32_t r = 0; r < fc.rowCount; ++r) {
            if (!fc.isAlive(r)) continue;
            const bool isNull = ((nw[r >> 6] >> (r & 63)) & 1ULL) != 0;
            if (isNull) {
                ++nullCount;
            } else {
                state->validity[outRow >> 3] |= static_cast<uint8_t>(1U << (outRow & 7));
            }
            ++outRow;
        }
        if (nullCount == 0) state->validity.clear();
    }
    a->null_count = nullCount;
    const void* validityPtr = state->validity.empty() ? nullptr : state->validity.data();

    if (colType == ColType::String) {
        state->offsets.resize(aliveN + 1, 0);
        size_t totalBytes = 0;
        uint32_t outRow = 0;
        for (uint32_t r = 0; r < fc.rowCount; ++r) {
            if (!fc.isAlive(r)) continue;
            totalBytes += col->getString(r).size();
            state->offsets[outRow + 1] = static_cast<int32_t>(totalBytes);
            ++outRow;
        }
        state->data.resize(totalBytes);
        size_t pos = 0;
        for (uint32_t r = 0; r < fc.rowCount; ++r) {
            if (!fc.isAlive(r)) continue;
            std::string_view sv = col->getString(r);
            if (!sv.empty()) {
                std::memcpy(state->data.data() + pos, sv.data(), sv.size());
                pos += sv.size();
            }
        }
        state->buffers = {validityPtr, state->offsets.data(), state->data.data()};
        a->n_buffers = 3;
    } else if (colType == ColType::Bool) {
        const size_t byteLen = (aliveN + 7) / 8;
        state->data.assign(byteLen, 0);
        const uint8_t* src = col->rawData();
        uint32_t outRow = 0;
        for (uint32_t r = 0; r < fc.rowCount; ++r) {
            if (!fc.isAlive(r)) continue;
            if (src && src[r] != 0) {
                state->data[outRow >> 3] |= static_cast<uint8_t>(1U << (outRow & 7));
            }
            ++outRow;
        }
        state->buffers = {validityPtr, state->data.data()};
        a->n_buffers = 2;
    } else {
        const size_t elemSz = colTypeElemSize(colType);
        const void* dataPtr = nullptr;
        if (denseAlive && col->rawData()) {
            // True zero-copy: retain shared_ptr<const ColumnChunk> in ArrowArray.
            state->pinnedChunk = col;
            dataPtr = col->rawData();
        } else {
            state->data.assign(static_cast<size_t>(aliveN) * elemSz, 0);
            const uint8_t* src = col->rawData();
            if (src) {
                uint32_t outRow = 0;
                for (uint32_t r = 0; r < fc.rowCount; ++r) {
                    if (!fc.isAlive(r)) continue;
                    std::memcpy(state->data.data() + outRow * elemSz, src + r * elemSz, elemSz);
                    ++outRow;
                }
            }
            dataPtr = state->data.data();
        }
        state->buffers = {validityPtr, dataPtr};
        a->n_buffers = 2;
        if (colType == ColType::Dict) {
            a->dictionary = exportDictValuesArray(dict);
        }
    }

    a->buffers = state->buffers.data();
    a->release = &releaseArrowArray;
    a->private_data = state;
    return a;
}

bool buildChunkArrowArray(const TableSnapshot& snap,
                          size_t chunkIdx,
                          ArrowArray* outArray,
                          std::string* outError) {
    if (!outArray) {
        if (outError) *outError = "null ArrowArray pointer";
        return false;
    }
    if (chunkIdx >= snap.chunks.size()) {
        if (outError) *outError = "chunk index out of range";
        return false;
    }
    const auto& fc = snap.chunks[chunkIdx];
    std::memset(outArray, 0, sizeof(*outArray));
    auto* state = new ArrayNodeState{};
    state->buffers = {nullptr};
    state->children.reserve(snap.schema.size());
    for (size_t c = 0; c < snap.schema.size(); ++c) {
        state->children.push_back(exportColumnArray(fc, c, snap.schema.columns[c].type, snap.dict));
    }
    outArray->length = static_cast<int64_t>(fc.aliveCount);
    outArray->null_count = 0;
    outArray->n_buffers = 1;
    outArray->buffers = state->buffers.data();
    outArray->n_children = static_cast<int64_t>(state->children.size());
    outArray->children = state->children.empty() ? nullptr : state->children.data();
    outArray->release = &releaseArrowArray;
    outArray->private_data = state;
    return true;
}

// ── Stream Export State ─────────────────────────────────────────────────────

struct SnapshotStreamState {
    std::shared_ptr<const TableSnapshot> snap;
    size_t nextChunk = 0;
    std::string lastError;
};

int streamGetSchema(ArrowArrayStream* st, ArrowSchema* out) {
    if (!st || !st->private_data || !out) return EINVAL;
    auto* s = static_cast<SnapshotStreamState*>(st->private_data);
    if (!buildStructSchema(s->snap->schema, out, &s->lastError)) return EINVAL;
    return 0;
}

int streamGetNext(ArrowArrayStream* st, ArrowArray* out) {
    if (!st || !st->private_data || !out) return EINVAL;
    auto* s = static_cast<SnapshotStreamState*>(st->private_data);
    std::memset(out, 0, sizeof(*out));
    while (s->nextChunk < s->snap->chunks.size() &&
           s->snap->chunks[s->nextChunk].aliveCount == 0) {
        ++s->nextChunk;
    }
    if (s->nextChunk >= s->snap->chunks.size()) {
        return 0;  // End of stream: out->release == nullptr
    }
    const size_t idx = s->nextChunk++;
    if (!buildChunkArrowArray(*s->snap, idx, out, &s->lastError)) {
        return EIO;
    }
    return 0;
}

const char* streamGetLastError(ArrowArrayStream* st) {
    if (!st || !st->private_data) return "invalid stream";
    auto* s = static_cast<SnapshotStreamState*>(st->private_data);
    return s->lastError.empty() ? nullptr : s->lastError.c_str();
}

void releaseSnapshotStream(ArrowArrayStream* st) {
    if (!st || !st->release) return;
    delete static_cast<SnapshotStreamState*>(st->private_data);
    std::memset(st, 0, sizeof(*st));
}

// ── Import Helpers ──────────────────────────────────────────────────────────

template <typename IndexT>
uint32_t readDictIndex(const void* buf, int64_t pos) {
    return static_cast<uint32_t>(static_cast<const IndexT*>(buf)[pos]);
}

bool readArrowDictEntries(const ArrowSchema* dictSchema,
                          const ArrowArray* dictArray,
                          Table& table,
                          std::vector<uint32_t>& remap) {
    if (!dictSchema || !dictArray || !dictSchema->format) return false;
    const bool large = std::strcmp(dictSchema->format, "U") == 0;
    if (!large && std::strcmp(dictSchema->format, "u") != 0) return false;
    if (dictArray->n_buffers < 3 || !dictArray->buffers[1]) return false;

    const char* bytes = static_cast<const char*>(dictArray->buffers[2]);
    const int64_t len = dictArray->length;
    const int64_t off = dictArray->offset;
    remap.resize(static_cast<size_t>(len), 0);

    for (int64_t i = 0; i < len; ++i) {
        const int64_t idx = off + i;
        int64_t s0 = 0, s1 = 0;
        if (large) {
            const auto* offs = static_cast<const int64_t*>(dictArray->buffers[1]);
            s0 = offs[idx];
            s1 = offs[idx + 1];
        } else {
            const auto* offs = static_cast<const int32_t*>(dictArray->buffers[1]);
            s0 = offs[idx];
            s1 = offs[idx + 1];
        }
        const size_t slen = static_cast<size_t>(s1 - s0);
        std::string_view sv = (slen > 0 && bytes) ? std::string_view(bytes + s0, slen)
                                                 : std::string_view{};
        remap[static_cast<size_t>(i)] = table.internString(sv);
    }
    return true;
}

bool canZeroCopyBatch(const Table& table,
                      const ArrowSchema* schema,
                      const ArrowArray* array,
                      const std::shared_ptr<const void>& owner) {
    if (!owner || array->length <= 0 || array->length > static_cast<int64_t>(kChunkRows)) {
        return false;
    }
    if (array->offset != 0 || array->null_count != 0) return false;
    if (array->buffers && array->n_buffers > 0 && array->buffers[0] != nullptr) return false;
    for (size_t c = 0; c < table.columnCount(); ++c) {
        const ArrowArray* colA = array->children[c];
        const ArrowSchema* colS = schema->children[c];
        if (!colA || !colS) return false;
        if (!isNumericZeroCopyType(table.schema().columns[c].type)) return false;
        if (colA->offset != 0 || colA->null_count != 0 || colA->length != array->length) return false;
        if (colA->n_buffers < 2 || !colA->buffers || colA->buffers[0] != nullptr || !colA->buffers[1]) {
            return false;
        }
    }
    return true;
}

bool importArrowBatch(Table& table,
                      const ArrowSchema* schema,
                      const ArrowArray* array,
                      std::shared_ptr<const void> owner,
                      std::string* outError) {
    if (!schema || !array) {
        if (outError) *outError = "null schema or array";
        return false;
    }
    Schema incoming;
    if (!inferSchemaFromArrow(schema, incoming, outError)) return false;
    if (incoming.size() != table.columnCount()) {
        if (outError) *outError = "Arrow column count does not match table schema";
        return false;
    }
    for (size_t c = 0; c < table.columnCount(); ++c) {
        if (incoming.columns[c].type != table.schema().columns[c].type) {
            if (outError) *outError = "Arrow column type mismatch at column " + std::to_string(c);
            return false;
        }
    }
    if (array->length == 0) return true;

    if (canZeroCopyBatch(table, schema, array, owner)) {
        const uint32_t n = static_cast<uint32_t>(array->length);
        std::vector<Table::ZeroCopyColumnRef> refs(table.columnCount());
        for (size_t c = 0; c < table.columnCount(); ++c) {
            const size_t elemSz = colTypeElemSize(table.schema().columns[c].type);
            refs[c].fixedData = static_cast<const uint8_t*>(array->children[c]->buffers[1]);
            refs[c].fixedBytes = static_cast<size_t>(n) * elemSz;
            refs[c].owner = owner;
        }
        return table.appendZeroCopyChunk(n, refs, outError);
    }

    const size_t nCols = table.columnCount();
    std::vector<std::vector<uint32_t>> dictRemaps(nCols);
    for (size_t c = 0; c < nCols; ++c) {
        if (table.schema().columns[c].type == ColType::Dict) {
            const ArrowSchema* cs = schema->children[c];
            const ArrowArray* ca = array->children[c];
            if (!readArrowDictEntries(cs->dictionary, ca->dictionary, table, dictRemaps[c])) {
                if (outError) *outError = "invalid Arrow dictionary column at index " + std::to_string(c);
                return false;
            }
        }
    }

    const int64_t totalRows = array->length;
    const int64_t batchOff = array->offset;
    for (int64_t base = 0; base < totalRows; base += static_cast<int64_t>(kChunkRows)) {
        const uint32_t sliceN = static_cast<uint32_t>(
            std::min<int64_t>(totalRows - base, static_cast<int64_t>(kChunkRows)));
        TableChunk chunk;
        chunk.columns.reserve(nCols);
        for (const auto& def : table.schema().columns) {
            chunk.columns.push_back(ColumnChunk::create(def.type));
        }
        chunk.rowCount = sliceN;
        chunk.aliveCount = sliceN;
        for (uint32_t r = 0; r < sliceN; ++r) {
            chunk.aliveWords[r >> 6] |= (1ULL << (r & 63));
        }

        for (size_t c = 0; c < nCols; ++c) {
            const ColType ct = table.schema().columns[c].type;
            const ArrowArray* ca = array->children[c];
            const ArrowSchema* cs = schema->children[c];
            auto& dst = chunk.columns[c];
            const int64_t colBase = batchOff + base + ca->offset;
            const uint8_t* valid = ca->n_buffers > 0
                ? static_cast<const uint8_t*>(ca->buffers[0])
                : nullptr;
            const uint8_t* parentValid = (array->n_buffers > 0 && array->buffers)
                ? static_cast<const uint8_t*>(array->buffers[0])
                : nullptr;

            auto rowIsNull = [&](uint32_t r) -> bool {
                if (parentValid) {
                    const int64_t pi = batchOff + base + static_cast<int64_t>(r);
                    if (((parentValid[pi >> 3] >> (pi & 7)) & 1U) == 0) return true;
                }
                if (valid) {
                    const int64_t ci = colBase + static_cast<int64_t>(r);
                    if (((valid[ci >> 3] >> (ci & 7)) & 1U) == 0) return true;
                }
                return false;
            };

            if (ct == ColType::String) {
                const bool large = std::strcmp(cs->format, "U") == 0;
                const char* bytes = static_cast<const char*>(ca->buffers[2]);
                for (uint32_t r = 0; r < sliceN; ++r) {
                    if (rowIsNull(r)) {
                        dst->setNull(r, true);
                        continue;
                    }
                    const int64_t ci = colBase + static_cast<int64_t>(r);
                    int64_t s0 = 0, s1 = 0;
                    if (large) {
                        const auto* offs = static_cast<const int64_t*>(ca->buffers[1]);
                        s0 = offs[ci];
                        s1 = offs[ci + 1];
                    } else {
                        const auto* offs = static_cast<const int32_t*>(ca->buffers[1]);
                        s0 = offs[ci];
                        s1 = offs[ci + 1];
                    }
                    const size_t slen = static_cast<size_t>(s1 - s0);
                    std::string_view sv = (slen > 0 && bytes)
                        ? std::string_view(bytes + s0, slen)
                        : std::string_view{};
                    dst->setString(r, sv);
                }
            } else if (ct == ColType::Bool) {
                const uint8_t* bits = static_cast<const uint8_t*>(ca->buffers[1]);
                uint8_t* dstBytes = dst->rawData();
                for (uint32_t r = 0; r < sliceN; ++r) {
                    if (rowIsNull(r)) {
                        dst->setNull(r, true);
                        continue;
                    }
                    const int64_t ci = colBase + static_cast<int64_t>(r);
                    dstBytes[r] = ((bits[ci >> 3] >> (ci & 7)) & 1U) ? 1 : 0;
                }
            } else if (ct == ColType::Dict) {
                const void* idxBuf = ca->buffers[1];
                uint32_t* dstIds = reinterpret_cast<uint32_t*>(dst->rawData());
                const auto& remap = dictRemaps[c];
                const char f = cs->format[0];
                for (uint32_t r = 0; r < sliceN; ++r) {
                    if (rowIsNull(r)) {
                        dst->setNull(r, true);
                        continue;
                    }
                    const int64_t ci = colBase + static_cast<int64_t>(r);
                    uint32_t srcId = 0;
                    if (f == 'i') srcId = readDictIndex<int32_t>(idxBuf, ci);
                    else if (f == 'I') srcId = readDictIndex<uint32_t>(idxBuf, ci);
                    else if (f == 's') srcId = readDictIndex<int16_t>(idxBuf, ci);
                    else if (f == 'S') srcId = readDictIndex<uint16_t>(idxBuf, ci);
                    else if (f == 'c') srcId = readDictIndex<int8_t>(idxBuf, ci);
                    else srcId = readDictIndex<uint8_t>(idxBuf, ci);
                    dstIds[r] = srcId < remap.size() ? remap[srcId] : 0;
                }
            } else {
                const size_t elemSz = colTypeElemSize(ct);
                const uint8_t* src = static_cast<const uint8_t*>(ca->buffers[1]);
                uint8_t* dstBytes = dst->rawData();
                std::memcpy(dstBytes, src + static_cast<size_t>(colBase) * elemSz,
                            static_cast<size_t>(sliceN) * elemSz);
                if (valid || parentValid) {
                    for (uint32_t r = 0; r < sliceN; ++r) {
                        if (rowIsNull(r)) dst->setNull(r, true);
                    }
                }
            }
        }

        if (!table.appendChunkDirect(std::move(chunk), outError)) return false;
    }
    return true;
}

}  // namespace

bool inferSchemaFromArrow(const ArrowSchema* schema, Schema& outSchema, std::string* outError) {
    if (!schema || !schema->format || std::strcmp(schema->format, "+s") != 0) {
        if (outError) *outError = "expected Arrow struct schema (\"+s\")";
        return false;
    }
    outSchema = Schema{};
    outSchema.columns.reserve(static_cast<size_t>(schema->n_children));
    for (int64_t i = 0; i < schema->n_children; ++i) {
        const ArrowSchema* c = schema->children ? schema->children[i] : nullptr;
        if (!c || !c->format) {
            if (outError) *outError = "null Arrow child schema";
            return false;
        }
        ColType ct = ColType::I32;
        if (!arrowFormatToColType(c->format, c->dictionary != nullptr, ct)) {
            if (outError) {
                *outError = std::string("unsupported Arrow format: ") + c->format;
            }
            return false;
        }
        std::string name = (c->name && c->name[0]) ? c->name : ("col_" + std::to_string(i));
        outSchema.addColumn(std::move(name), ct);
    }
    return true;
}

bool exportChunkToArrow(const TableSnapshot& snap,
                        size_t chunkIdx,
                        ArrowSchema* outSchema,
                        ArrowArray* outArray,
                        std::string* outError) {
    if (!outSchema || !outArray) {
        if (outError) *outError = "null output Arrow struct";
        return false;
    }
    if (!buildStructSchema(snap.schema, outSchema, outError)) return false;
    if (!buildChunkArrowArray(snap, chunkIdx, outArray, outError)) {
        if (outSchema->release) outSchema->release(outSchema);
        return false;
    }
    return true;
}

bool exportSnapshotToArrowStream(std::shared_ptr<const TableSnapshot> snap,
                                 ArrowArrayStream* outStream,
                                 std::string* outError) {
    if (!snap || !outStream) {
        if (outError) *outError = "null snapshot or ArrowArrayStream";
        return false;
    }
    std::memset(outStream, 0, sizeof(*outStream));
    auto* state = new SnapshotStreamState{std::move(snap), 0, {}};
    outStream->get_schema = &streamGetSchema;
    outStream->get_next = &streamGetNext;
    outStream->get_last_error = &streamGetLastError;
    outStream->release = &releaseSnapshotStream;
    outStream->private_data = state;
    return true;
}

bool importFromArrow(Table& table,
                     const ArrowSchema* schema,
                     const ArrowArray* array,
                     std::string* outError) {
    return importArrowBatch(table, schema, array, nullptr, outError);
}

bool importFromArrowStream(Table& table, ArrowArrayStream* stream, std::string* outError) {
    if (!stream || !stream->get_schema || !stream->get_next) {
        if (outError) *outError = "invalid ArrowArrayStream";
        return false;
    }

    auto streamCloser = [](ArrowArrayStream* s) {
        if (s && s->release) s->release(s);
    };
    std::unique_ptr<ArrowArrayStream, decltype(streamCloser)> guard(stream, streamCloser);

    ArrowSchema schema{};
    if (stream->get_schema(stream, &schema) != 0) {
        const char* msg = stream->get_last_error ? stream->get_last_error(stream) : nullptr;
        if (outError) *outError = msg ? msg : "ArrowArrayStream::get_schema failed";
        return false;
    }
    auto schemaCloser = [](ArrowSchema* s) {
        if (s && s->release) s->release(s);
    };
    std::unique_ptr<ArrowSchema, decltype(schemaCloser)> schemaGuard(&schema, schemaCloser);

    while (true) {
        auto* rawBatch = new ArrowArray{};
        if (stream->get_next(stream, rawBatch) != 0) {
            delete rawBatch;
            const char* msg = stream->get_last_error ? stream->get_last_error(stream) : nullptr;
            if (outError) *outError = msg ? msg : "ArrowArrayStream::get_next failed";
            return false;
        }
        if (!rawBatch->release) {
            delete rawBatch;
            break;  // End of stream.
        }
        std::shared_ptr<ArrowArray> batchOwner(rawBatch, [](ArrowArray* a) {
            if (a && a->release) a->release(a);
            delete a;
        });
        if (!importArrowBatch(table, &schema, batchOwner.get(), batchOwner, outError)) {
            return false;
        }
    }
    return true;
}

std::shared_ptr<Table> tableFromArrowStream(ArrowArrayStream* stream, std::string* outError) {
    if (!stream || !stream->get_schema || !stream->get_next) {
        if (outError) *outError = "invalid ArrowArrayStream";
        return nullptr;
    }
    ArrowSchema schema{};
    if (stream->get_schema(stream, &schema) != 0) {
        const char* msg = stream->get_last_error ? stream->get_last_error(stream) : nullptr;
        if (outError) *outError = msg ? msg : "ArrowArrayStream::get_schema failed";
        if (stream->release) stream->release(stream);
        return nullptr;
    }
    Schema btSchema;
    const bool okSchema = inferSchemaFromArrow(&schema, btSchema, outError);
    if (schema.release) schema.release(&schema);
    if (!okSchema) {
        if (stream->release) stream->release(stream);
        return nullptr;
    }
    auto tbl = std::make_shared<Table>(btSchema.columns);
    if (!importFromArrowStream(*tbl, stream, outError)) return nullptr;
    return tbl;
}

}  // namespace brotable
