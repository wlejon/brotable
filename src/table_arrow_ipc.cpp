#include "brotable/table_arrow_ipc.h"

#include "arrow_ipc_fb.h"
#include "brotable/table_chunk.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace brotable {
namespace {

constexpr uint32_t kIpcContinuation = 0xFFFFFFFFu;
constexpr uint16_t kArrowMetaVersionV5 = 4;
constexpr char kArrowFileMagic[6] = {'A', 'R', 'R', 'O', 'W', '1'};
constexpr size_t kBufferAlign = 64;

using ipc_detail::FbBuilder;
using ipc_detail::FbTableView;

inline size_t alignUp(size_t n, size_t a) {
    return (n + a - 1) & ~(a - 1);
}

struct IpcFieldNode {
    int64_t length = 0;
    int64_t nullCount = 0;
};

struct IpcBuffer {
    int64_t offset = 0;
    int64_t length = 0;
};

struct IpcBlock {
    int64_t offset = 0;
    int32_t metaDataLength = 0;
    int64_t bodyLength = 0;
};

// Encodes Arrow Schema table inside FbBuilder.
uint32_t encodeArrowSchema(FbBuilder& fb, const Schema& schema) {
    std::vector<uint32_t> fieldOffs;
    fieldOffs.reserve(schema.columns.size());

    for (size_t c = 0; c < schema.columns.size(); ++c) {
        const auto& col = schema.columns[c];
        const uint32_t nameOff = fb.createString(col.name);
        uint8_t typeType = 2;
        uint32_t typeOff = 0;
        uint32_t dictOff = 0;

        switch (col.type) {
            case ColType::I32:
            case ColType::U32:
            case ColType::I64:
            case ColType::U64: {
                typeType = 2;  // Int
                fb.startTable(2);
                fb.addFieldScalar<int32_t>(
                    0, (col.type == ColType::I64 || col.type == ColType::U64) ? 64 : 32, 0);
                fb.addFieldScalar<uint8_t>(
                    1, (col.type == ColType::I32 || col.type == ColType::I64) ? 1 : 0, 0);
                typeOff = fb.endTable();
                break;
            }
            case ColType::F32:
            case ColType::F64: {
                typeType = 3;  // FloatingPoint
                fb.startTable(1);
                fb.addFieldScalar<int16_t>(0, col.type == ColType::F32 ? 1 : 2, 0);
                typeOff = fb.endTable();
                break;
            }
            case ColType::Bool: {
                typeType = 6;  // Bool
                fb.startTable(0);
                typeOff = fb.endTable();
                break;
            }
            case ColType::String: {
                typeType = 5;  // Utf8
                fb.startTable(0);
                typeOff = fb.endTable();
                break;
            }
            case ColType::Dict: {
                typeType = 5;  // Utf8 value type + DictionaryEncoding
                fb.startTable(0);
                typeOff = fb.endTable();

                fb.startTable(2);
                fb.addFieldScalar<int32_t>(0, 32, 0);
                fb.addFieldScalar<uint8_t>(1, 0, 0);  // unsigned uint32 indices
                const uint32_t idxTypeOff = fb.endTable();

                fb.startTable(3);
                fb.addFieldScalar<int64_t>(0, 0, -1);  // id = 0
                fb.addFieldOffset(1, idxTypeOff);
                dictOff = fb.endTable();
                break;
            }
        }

        const uint32_t childrenOff = fb.createOffsetVector({});
        fb.startTable(6);
        fb.addFieldOffset(0, nameOff);
        fb.addFieldScalar<uint8_t>(1, 1, 0);  // nullable
        fb.addFieldScalar<uint8_t>(2, typeType, 0);
        fb.addFieldOffset(3, typeOff);
        fb.addFieldOffset(4, dictOff);
        fb.addFieldOffset(5, childrenOff);
        fieldOffs.push_back(fb.endTable());
    }

    const uint32_t fieldsOff = fb.createOffsetVector(fieldOffs);
    fb.startTable(2);
    fb.addFieldOffset(1, fieldsOff);
    return fb.endTable();
}

uint32_t encodeRecordBatchTable(FbBuilder& fb,
                                int64_t length,
                                const std::vector<IpcFieldNode>& nodes,
                                const std::vector<IpcBuffer>& bufs) {
    const uint32_t nodesOff = fb.createStructVector(nodes.size(), 16, 8, [&]() {
        for (size_t i = nodes.size(); i > 0; --i) {
            fb.pushScalar<int64_t>(nodes[i - 1].nullCount);
            fb.pushScalar<int64_t>(nodes[i - 1].length);
        }
    });
    const uint32_t bufsOff = fb.createStructVector(bufs.size(), 16, 8, [&]() {
        for (size_t i = bufs.size(); i > 0; --i) {
            fb.pushScalar<int64_t>(bufs[i - 1].length);
            fb.pushScalar<int64_t>(bufs[i - 1].offset);
        }
    });
    fb.startTable(3);
    fb.addFieldScalar<int64_t>(0, length, 0);
    fb.addFieldOffset(1, nodesOff);
    fb.addFieldOffset(2, bufsOff);
    return fb.endTable();
}

IpcBlock appendIpcMessage(std::vector<uint8_t>& out,
                          const uint8_t* metaData,
                          size_t metaSize,
                          const uint8_t* bodyData,
                          size_t bodySize) {
    IpcBlock blk;
    blk.offset = static_cast<int64_t>(out.size());
    const size_t paddedMeta = alignUp(metaSize, 8);
    blk.metaDataLength = static_cast<int32_t>(8 + paddedMeta);
    const size_t paddedBody = alignUp(bodySize, 8);
    blk.bodyLength = static_cast<int64_t>(paddedBody);

    const size_t oldSz = out.size();
    out.resize(oldSz + 8 + paddedMeta + paddedBody, 0);
    std::memcpy(out.data() + oldSz, &kIpcContinuation, 4);
    const int32_t metaLen32 = static_cast<int32_t>(paddedMeta);
    std::memcpy(out.data() + oldSz + 4, &metaLen32, 4);
    if (metaSize > 0) std::memcpy(out.data() + oldSz + 8, metaData, metaSize);
    if (bodySize > 0) std::memcpy(out.data() + oldSz + 8 + paddedMeta, bodyData, bodySize);
    return blk;
}

void buildRecordBatchFromChunk(const TableSnapshot::FrozenChunk& fc,
                               const Schema& schema,
                               std::vector<IpcFieldNode>& nodes,
                               std::vector<IpcBuffer>& bufs,
                               std::vector<uint8_t>& body) {
    const uint32_t n = fc.aliveCount;
    const bool dense = fc.allAlive();
    nodes.clear();
    bufs.clear();
    body.clear();

    auto appendBodyBuf = [&](const void* src, size_t len) -> IpcBuffer {
        const size_t aligned = alignUp(body.size(), kBufferAlign);
        body.resize(aligned, 0);
        const int64_t off = static_cast<int64_t>(body.size());
        if (len > 0) {
            body.resize(aligned + len);
            if (src) std::memcpy(body.data() + aligned, src, len);
        }
        return IpcBuffer{off, static_cast<int64_t>(len)};
    };

    for (size_t c = 0; c < schema.columns.size(); ++c) {
        const ColType ct = schema.columns[c].type;
        const auto& col = fc.columns[c];
        std::vector<uint8_t> validity;
        int64_t nullCount = 0;
        if (const uint64_t* nw = col->nullWordsData()) {
            validity.assign((n + 7) / 8, 0);
            uint32_t outRow = 0;
            for (uint32_t r = 0; r < fc.rowCount; ++r) {
                if (!fc.isAlive(r)) continue;
                if (((nw[r >> 6] >> (r & 63)) & 1ULL) != 0) {
                    ++nullCount;
                } else {
                    validity[outRow >> 3] |= static_cast<uint8_t>(1U << (outRow & 7));
                }
                ++outRow;
            }
            if (nullCount == 0) validity.clear();
        }
        nodes.push_back(IpcFieldNode{static_cast<int64_t>(n), nullCount});
        bufs.push_back(appendBodyBuf(validity.empty() ? nullptr : validity.data(), validity.size()));

        if (ct == ColType::String) {
            std::vector<int32_t> offs(n + 1, 0);
            size_t totalBytes = 0;
            uint32_t outRow = 0;
            for (uint32_t r = 0; r < fc.rowCount; ++r) {
                if (!fc.isAlive(r)) continue;
                totalBytes += col->getString(r).size();
                offs[outRow + 1] = static_cast<int32_t>(totalBytes);
                ++outRow;
            }
            bufs.push_back(appendBodyBuf(offs.data(), offs.size() * sizeof(int32_t)));
            std::vector<uint8_t> bytes(totalBytes);
            size_t pos = 0;
            for (uint32_t r = 0; r < fc.rowCount; ++r) {
                if (!fc.isAlive(r)) continue;
                std::string_view sv = col->getString(r);
                if (!sv.empty()) {
                    std::memcpy(bytes.data() + pos, sv.data(), sv.size());
                    pos += sv.size();
                }
            }
            bufs.push_back(appendBodyBuf(bytes.data(), bytes.size()));
        } else if (ct == ColType::Bool) {
            std::vector<uint8_t> bits((n + 7) / 8, 0);
            const uint8_t* src = col->rawData();
            uint32_t outRow = 0;
            for (uint32_t r = 0; r < fc.rowCount; ++r) {
                if (!fc.isAlive(r)) continue;
                if (src && src[r] != 0) bits[outRow >> 3] |= static_cast<uint8_t>(1U << (outRow & 7));
                ++outRow;
            }
            bufs.push_back(appendBodyBuf(bits.data(), bits.size()));
        } else {
            const size_t elemSz = colTypeElemSize(ct);
            if (dense && col->rawData()) {
                bufs.push_back(appendBodyBuf(col->rawData(), static_cast<size_t>(n) * elemSz));
            } else {
                std::vector<uint8_t> compact(static_cast<size_t>(n) * elemSz, 0);
                const uint8_t* src = col->rawData();
                if (src) {
                    uint32_t outRow = 0;
                    for (uint32_t r = 0; r < fc.rowCount; ++r) {
                        if (!fc.isAlive(r)) continue;
                        std::memcpy(compact.data() + outRow * elemSz, src + r * elemSz, elemSz);
                        ++outRow;
                    }
                }
                bufs.push_back(appendBodyBuf(compact.data(), compact.size()));
            }
        }
    }
}

bool encodeDictionaryBatchMessage(const std::shared_ptr<StringDictionary>& dict,
                                  std::vector<uint8_t>& outMeta,
                                  std::vector<uint8_t>& outBody) {
    const uint32_t n = dict ? static_cast<uint32_t>(dict->size()) : 0;
    std::vector<int32_t> offs(n + 1, 0);
    size_t totalBytes = 0;
    for (uint32_t i = 0; i < n; ++i) {
        totalBytes += dict->get(i).size();
        offs[i + 1] = static_cast<int32_t>(totalBytes);
    }
    outBody.clear();
    const size_t offsBytes = alignUp(offs.size() * sizeof(int32_t), kBufferAlign);
    outBody.resize(offsBytes + totalBytes, 0);
    std::memcpy(outBody.data(), offs.data(), offs.size() * sizeof(int32_t));
    size_t pos = offsBytes;
    for (uint32_t i = 0; i < n; ++i) {
        std::string s = dict->get(i);
        if (!s.empty()) {
            std::memcpy(outBody.data() + pos, s.data(), s.size());
            pos += s.size();
        }
    }
    std::vector<IpcFieldNode> nodes = {IpcFieldNode{static_cast<int64_t>(n), 0}};
    std::vector<IpcBuffer> bufs = {
        IpcBuffer{0, 0},
        IpcBuffer{0, static_cast<int64_t>(offs.size() * sizeof(int32_t))},
        IpcBuffer{static_cast<int64_t>(offsBytes), static_cast<int64_t>(totalBytes)},
    };
    FbBuilder fb;
    const uint32_t rbOff = encodeRecordBatchTable(fb, static_cast<int64_t>(n), nodes, bufs);
    fb.startTable(3);
    fb.addFieldScalar<int64_t>(0, 0, -1);  // id = 0
    fb.addFieldOffset(1, rbOff);
    const uint32_t dbOff = fb.endTable();

    fb.startTable(4);
    fb.addFieldScalar<uint16_t>(0, kArrowMetaVersionV5, 0);
    fb.addFieldScalar<uint8_t>(1, 2, 0);  // MessageHeader::DictionaryBatch
    fb.addFieldOffset(2, dbOff);
    fb.addFieldScalar<int64_t>(3, static_cast<int64_t>(alignUp(outBody.size(), 8)), 0);
    fb.finish(fb.endTable());
    outMeta.assign(fb.data(), fb.data() + fb.size());
    return true;
}

bool emitArrowIpcMessages(const TableSnapshot& snap,
                          std::vector<uint8_t>& outBytes,
                          std::vector<IpcBlock>* outDictBlocks,
                          std::vector<IpcBlock>* outBatchBlocks) {
    FbBuilder sfb;
    const uint32_t schemaOff = encodeArrowSchema(sfb, snap.schema);
    sfb.startTable(4);
    sfb.addFieldScalar<uint16_t>(0, kArrowMetaVersionV5, 0);
    sfb.addFieldScalar<uint8_t>(1, 1, 0);  // MessageHeader::Schema
    sfb.addFieldOffset(2, schemaOff);
    sfb.finish(sfb.endTable());
    appendIpcMessage(outBytes, sfb.data(), sfb.size(), nullptr, 0);

    bool hasDictCol = false;
    for (const auto& c : snap.schema.columns) {
        if (c.type == ColType::Dict) { hasDictCol = true; break; }
    }
    if (hasDictCol) {
        std::vector<uint8_t> dMeta, dBody;
        encodeDictionaryBatchMessage(snap.dict, dMeta, dBody);
        IpcBlock blk = appendIpcMessage(outBytes, dMeta.data(), dMeta.size(), dBody.data(), dBody.size());
        if (outDictBlocks) outDictBlocks->push_back(blk);
    }

    std::vector<IpcFieldNode> nodes;
    std::vector<IpcBuffer> bufs;
    std::vector<uint8_t> body;
    for (const auto& fc : snap.chunks) {
        if (fc.aliveCount == 0) continue;
        buildRecordBatchFromChunk(fc, snap.schema, nodes, bufs, body);
        FbBuilder fb;
        const uint32_t rbOff = encodeRecordBatchTable(fb, fc.aliveCount, nodes, bufs);
        fb.startTable(4);
        fb.addFieldScalar<uint16_t>(0, kArrowMetaVersionV5, 0);
        fb.addFieldScalar<uint8_t>(1, 3, 0);  // MessageHeader::RecordBatch
        fb.addFieldOffset(2, rbOff);
        fb.addFieldScalar<int64_t>(3, static_cast<int64_t>(alignUp(body.size(), 8)), 0);
        fb.finish(fb.endTable());
        IpcBlock blk = appendIpcMessage(outBytes, fb.data(), fb.size(), body.data(), body.size());
        if (outBatchBlocks) outBatchBlocks->push_back(blk);
    }
    return true;
}

bool decodeArrowSchemaTable(const uint8_t* buf, size_t sz, size_t schemaPos,
                            Schema& outSchema, std::vector<bool>& outHasDict,
                            std::string* outError) {
    FbTableView st;
    if (!st.init(buf, sz, schemaPos)) {
        if (outError) *outError = "invalid Arrow IPC Schema flatbuffer";
        return false;
    }
    size_t fieldsPos = 0;
    uint32_t nFields = 0;
    if (!st.readVectorHeader(1, fieldsPos, nFields) || fieldsPos + nFields * 4 > sz) {
        if (outError) *outError = "invalid Arrow IPC Schema fields vector";
        return false;
    }
    outSchema = Schema{};
    outHasDict.assign(nFields, false);
    for (uint32_t i = 0; i < nFields; ++i) {
        uint32_t rel = 0;
        std::memcpy(&rel, buf + fieldsPos + i * 4, 4);
        const size_t fPos = fieldsPos + i * 4 + rel;
        FbTableView ft;
        if (!ft.init(buf, sz, fPos)) {
            if (outError) *outError = "invalid Arrow IPC Field";
            return false;
        }
        std::string name = ft.readString(0);
        if (name.empty()) name = "col_" + std::to_string(i);
        const uint8_t typeType = ft.scalar<uint8_t>(2, 0);
        size_t typePos = 0;
        FbTableView tt;
        if (typeType == 2 || typeType == 3) {
            if (!ft.followOffset(3, typePos) || !tt.init(buf, sz, typePos)) {
                if (outError) *outError = "invalid Arrow IPC type table";
                return false;
            }
        }
        size_t dictPos = 0;
        const bool isDict = ft.followOffset(4, dictPos);
        outHasDict[i] = isDict;

        ColType ct = ColType::I32;
        if (isDict) {
            ct = ColType::Dict;
        } else if (typeType == 2) {
            const int32_t bits = tt.scalar<int32_t>(0, 32);
            const uint8_t isSigned = tt.scalar<uint8_t>(1, 1);
            if (bits == 64) ct = isSigned ? ColType::I64 : ColType::U64;
            else ct = isSigned ? ColType::I32 : ColType::U32;
        } else if (typeType == 3) {
            const int16_t prec = tt.scalar<int16_t>(0, 2);
            ct = (prec == 1) ? ColType::F32 : ColType::F64;
        } else if (typeType == 5) {
            ct = ColType::String;
        } else if (typeType == 6) {
            ct = ColType::Bool;
        } else {
            if (outError) *outError = "unsupported Arrow IPC type: " + std::to_string(typeType);
            return false;
        }
        outSchema.addColumn(std::move(name), ct);
    }
    return true;
}

bool decodeRecordBatchInto(const uint8_t* metaBuf, size_t metaSz, size_t rbPos,
                           const uint8_t* bodyPtr, size_t bodySz,
                           const Schema& schema,
                           const std::shared_ptr<StringDictionary>& dict,
                           const std::vector<uint32_t>* dictRemap,
                           const std::shared_ptr<const void>& mmapOwner,
                           std::vector<TableSnapshot::FrozenChunk>* outFrozen,
                           Table* outMutable,
                           uint64_t versionTag,
                           std::string* outError) {
    FbTableView rb;
    if (!rb.init(metaBuf, metaSz, rbPos)) return false;
    const int64_t length = rb.scalar<int64_t>(0, 0);
    if (length <= 0) return true;

    size_t nodesPos = 0, bufsPos = 0;
    uint32_t nNodes = 0, nBufs = 0;
    if (!rb.readVectorHeader(1, nodesPos, nNodes) || !rb.readVectorHeader(2, bufsPos, nBufs) ||
        nodesPos + nNodes * 16 > metaSz || bufsPos + nBufs * 16 > metaSz ||
        nNodes < schema.columns.size()) {
        if (outError) *outError = "corrupted Arrow IPC RecordBatch vectors";
        return false;
    }
    std::vector<IpcFieldNode> nodes(nNodes);
    for (uint32_t i = 0; i < nNodes; ++i) {
        std::memcpy(&nodes[i].length, metaBuf + nodesPos + i * 16, 8);
        std::memcpy(&nodes[i].nullCount, metaBuf + nodesPos + i * 16 + 8, 8);
    }
    std::vector<IpcBuffer> bufs(nBufs);
    for (uint32_t i = 0; i < nBufs; ++i) {
        std::memcpy(&bufs[i].offset, metaBuf + bufsPos + i * 16, 8);
        std::memcpy(&bufs[i].length, metaBuf + bufsPos + i * 16 + 8, 8);
    }

    auto bufView = [&](size_t idx, const uint8_t*& ptr, size_t& len) -> bool {
        if (idx >= bufs.size()) return false;
        const int64_t off = bufs[idx].offset;
        const int64_t blen = bufs[idx].length;
        if (blen < 0 || off < 0 || static_cast<size_t>(off + blen) > bodySz) return false;
        ptr = bodyPtr + off;
        len = static_cast<size_t>(blen);
        return true;
    };

    const size_t nCols = schema.columns.size();
    std::vector<size_t> colValIdx(nCols, 0);
    std::vector<size_t> colDataIdx(nCols, 0);
    std::vector<size_t> colStrBytesIdx(nCols, 0);
    size_t bCursor = 0;
    for (size_t c = 0; c < nCols; ++c) {
        colValIdx[c] = bCursor++;
        if (schema.columns[c].type == ColType::String) {
            colDataIdx[c] = bCursor++;
            colStrBytesIdx[c] = bCursor++;
        } else {
            colDataIdx[c] = bCursor++;
        }
    }
    if (bCursor > bufs.size()) {
        if (outError) *outError = "truncated Arrow IPC RecordBatch buffer list";
        return false;
    }

    for (int64_t base = 0; base < length; base += static_cast<int64_t>(kChunkRows)) {
        const uint32_t sliceN = static_cast<uint32_t>(
            std::min<int64_t>(length - base, static_cast<int64_t>(kChunkRows)));
        TableChunk chunk;
        chunk.dirtyVersion = versionTag;
        chunk.rowCount = sliceN;
        chunk.aliveCount = sliceN;
        for (uint32_t r = 0; r < sliceN; ++r) chunk.aliveWords[r >> 6] |= (1ULL << (r & 63));
        chunk.columns.reserve(nCols);

        for (size_t c = 0; c < nCols; ++c) {
            const ColType ct = schema.columns[c].type;
            const uint8_t* valPtr = nullptr;
            size_t valLen = 0;
            const uint8_t* dataPtr = nullptr;
            size_t dataLen = 0;
            if (!bufView(colValIdx[c], valPtr, valLen) || !bufView(colDataIdx[c], dataPtr, dataLen)) {
                if (outError) *outError = "Arrow IPC buffer out of bounds";
                return false;
            }
            const bool hasNulls = (nodes[c].nullCount > 0 && valLen > 0);
            const bool isFixedZeroCopy = mmapOwner && !hasNulls && base == 0 && sliceN == length &&
                                         ct != ColType::String && ct != ColType::Bool &&
                                         (ct != ColType::Dict || !dictRemap);
            if (isFixedZeroCopy) {
                chunk.columns.push_back(ColumnChunk::createMapped(
                    ct, dataPtr, dataLen, nullptr, 0, mmapOwner, nullptr));
                continue;
            }

            auto col = ColumnChunk::create(ct);
            auto rowIsNull = [&](uint32_t r) -> bool {
                if (!hasNulls) return false;
                const int64_t gi = base + static_cast<int64_t>(r);
                return ((valPtr[gi >> 3] >> (gi & 7)) & 1U) == 0;
            };

            if (ct == ColType::String) {
                const uint8_t* strPtr = nullptr;
                size_t strLen = 0;
                if (!bufView(colStrBytesIdx[c], strPtr, strLen)) return false;
                const int32_t* offs = reinterpret_cast<const int32_t*>(dataPtr);
                for (uint32_t r = 0; r < sliceN; ++r) {
                    if (rowIsNull(r)) { col->setNull(r, true); continue; }
                    const int64_t gi = base + static_cast<int64_t>(r);
                    const int32_t s0 = offs[gi];
                    const int32_t s1 = offs[gi + 1];
                    const size_t slen = static_cast<size_t>(s1 - s0);
                    col->setString(r, (slen > 0 && strPtr)
                                          ? std::string_view(reinterpret_cast<const char*>(strPtr + s0), slen)
                                          : std::string_view{});
                }
            } else if (ct == ColType::Bool) {
                uint8_t* dst = col->rawData();
                for (uint32_t r = 0; r < sliceN; ++r) {
                    if (rowIsNull(r)) { col->setNull(r, true); continue; }
                    const int64_t gi = base + static_cast<int64_t>(r);
                    dst[r] = ((dataPtr[gi >> 3] >> (gi & 7)) & 1U) ? 1 : 0;
                }
            } else if (ct == ColType::Dict && dictRemap) {
                const uint32_t* srcIds = reinterpret_cast<const uint32_t*>(dataPtr);
                uint32_t* dstIds = reinterpret_cast<uint32_t*>(col->rawData());
                for (uint32_t r = 0; r < sliceN; ++r) {
                    if (rowIsNull(r)) { col->setNull(r, true); continue; }
                    const uint32_t rawId = srcIds[base + r];
                    dstIds[r] = rawId < dictRemap->size() ? (*dictRemap)[rawId] : 0;
                }
            } else {
                const size_t elemSz = colTypeElemSize(ct);
                std::memcpy(col->rawData(), dataPtr + static_cast<size_t>(base) * elemSz,
                            static_cast<size_t>(sliceN) * elemSz);
                if (hasNulls) {
                    for (uint32_t r = 0; r < sliceN; ++r) {
                        if (rowIsNull(r)) col->setNull(r, true);
                    }
                }
            }
            chunk.columns.push_back(std::move(col));
        }

        if (outMutable) {
            if (!outMutable->appendChunkDirect(std::move(chunk), outError)) return false;
        } else if (outFrozen) {
            TableSnapshot::FrozenChunk fc;
            fc.chunkId = static_cast<uint64_t>(outFrozen->size() + 1);
            fc.dirtyVersion = versionTag;
            fc.rowCount = chunk.rowCount;
            fc.aliveCount = chunk.aliveCount;
            fc.aliveWords = chunk.aliveWords;
            fc.columns.reserve(nCols);
            for (auto& cc : chunk.columns) fc.columns.push_back(cc);
            outFrozen->push_back(std::move(fc));
        }
    }
    return true;
}

bool decodeDictBatch(const uint8_t* metaBuf, size_t metaSz, size_t dbPos,
                     const uint8_t* bodyPtr, size_t bodySz,
                     const std::shared_ptr<StringDictionary>& dict,
                     std::vector<uint32_t>* outRemap,
                     std::string* outError) {
    FbTableView db;
    if (!db.init(metaBuf, metaSz, dbPos)) return false;
    size_t rbPos = 0;
    FbTableView rb;
    if (!db.followOffset(1, rbPos) || !rb.init(metaBuf, metaSz, rbPos)) {
        if (outError) *outError = "invalid DictionaryBatch RecordBatch";
        return false;
    }
    const int64_t n = rb.scalar<int64_t>(0, 0);
    size_t bufsPos = 0;
    uint32_t nBufs = 0;
    if (!rb.readVectorHeader(2, bufsPos, nBufs) || nBufs < 3 || bufsPos + 48 > metaSz) return false;
    IpcBuffer offsB{}, bytesB{};
    std::memcpy(&offsB.offset, metaBuf + bufsPos + 16, 8);
    std::memcpy(&offsB.length, metaBuf + bufsPos + 24, 8);
    std::memcpy(&bytesB.offset, metaBuf + bufsPos + 32, 8);
    std::memcpy(&bytesB.length, metaBuf + bufsPos + 40, 8);
    if (offsB.offset < 0 || bytesB.offset < 0 ||
        static_cast<size_t>(offsB.offset + offsB.length) > bodySz ||
        static_cast<size_t>(bytesB.offset + bytesB.length) > bodySz) {
        return false;
    }
    const int32_t* offs = reinterpret_cast<const int32_t*>(bodyPtr + offsB.offset);
    const char* strPtr = reinterpret_cast<const char*>(bodyPtr + bytesB.offset);
    if (outRemap) outRemap->resize(static_cast<size_t>(n));
    for (int64_t i = 0; i < n; ++i) {
        const size_t slen = static_cast<size_t>(offs[i + 1] - offs[i]);
        std::string_view sv = (slen > 0) ? std::string_view(strPtr + offs[i], slen) : std::string_view{};
        const uint32_t id = dict->intern(sv);
        if (outRemap) (*outRemap)[static_cast<size_t>(i)] = id;
    }
    return true;
}

struct MmapFileHolder {
    const uint8_t* ptr = nullptr;
    size_t size = 0;
#if defined(_WIN32)
    HANDLE hFile = INVALID_HANDLE_VALUE;
    HANDLE hMap = nullptr;
#endif
    ~MmapFileHolder() {
#if defined(_WIN32)
        if (ptr) UnmapViewOfFile(ptr);
        if (hMap) CloseHandle(hMap);
        if (hFile != INVALID_HANDLE_VALUE) CloseHandle(hFile);
#else
        if (ptr && ptr != MAP_FAILED && size > 0) munmap(const_cast<uint8_t*>(ptr), size);
#endif
    }
};

std::shared_ptr<MmapFileHolder> mmapReadOnlyFile(const std::string& path, std::string* outError) {
#if defined(_WIN32)
    std::wstring wpath(path.begin(), path.end());
    HANDLE hf = CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) {
        if (outError) *outError = "failed to open file for mmap: " + path;
        return nullptr;
    }
    LARGE_INTEGER li{};
    GetFileSizeEx(hf, &li);
    const size_t sz = static_cast<size_t>(li.QuadPart);
    HANDLE hm = CreateFileMappingW(hf, nullptr, PAGE_READONLY, 0, 0, nullptr);
    void* p = hm ? MapViewOfFile(hm, FILE_MAP_READ, 0, 0, 0) : nullptr;
    if (!p) {
        if (hm) CloseHandle(hm);
        CloseHandle(hf);
        if (outError) *outError = "mmap failed: " + path;
        return nullptr;
    }
    auto h = std::make_shared<MmapFileHolder>();
    h->ptr = static_cast<const uint8_t*>(p);
    h->size = sz;
    h->hFile = hf;
    h->hMap = hm;
    return h;
#else
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        if (outError) *outError = "failed to open file for mmap: " + path;
        return nullptr;
    }
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size < 16) {
        ::close(fd);
        if (outError) *outError = "invalid Arrow IPC file size: " + path;
        return nullptr;
    }
    const size_t sz = static_cast<size_t>(st.st_size);
    void* p = ::mmap(nullptr, sz, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (p == MAP_FAILED) {
        if (outError) *outError = "mmap failed: " + path;
        return nullptr;
    }
    auto h = std::make_shared<MmapFileHolder>();
    h->ptr = static_cast<const uint8_t*>(p);
    h->size = sz;
    return h;
#endif
}

bool decodeArrowStreamMessages(const uint8_t* data,
                               size_t size,
                               const std::shared_ptr<const void>& mmapOwner,
                               std::shared_ptr<Table>* outMutable,
                               std::shared_ptr<const TableSnapshot>* outSnapshot,
                               std::string* outError) {
    size_t pos = 0;
    Schema schema;
    bool haveSchema = false;
    std::vector<bool> hasDictCol;
    auto dict = std::make_shared<StringDictionary>();
    std::vector<uint32_t> dictRemap;
    bool haveDictRemap = false;
    std::vector<TableSnapshot::FrozenChunk> frozenChunks;
    std::shared_ptr<Table> tbl;

    while (pos + 4 <= size) {
        uint32_t first = 0;
        std::memcpy(&first, data + pos, 4);
        int32_t metaSize = 0;
        size_t metaOff = 0;
        if (first == kIpcContinuation) {
            if (pos + 8 > size) break;
            std::memcpy(&metaSize, data + pos + 4, 4);
            metaOff = pos + 8;
        } else {
            metaSize = static_cast<int32_t>(first);
            metaOff = pos + 4;
        }
        if (metaSize == 0) break;  // EOS
        if (metaSize < 0 || metaOff + static_cast<size_t>(metaSize) > size) {
            if (outError) *outError = "truncated Arrow IPC message metadata";
            return false;
        }
        const uint8_t* metaBuf = data + metaOff;
        const size_t metaSz = static_cast<size_t>(metaSize);
        if (metaSz < 4) return false;
        uint32_t rootOff = 0;
        std::memcpy(&rootOff, metaBuf, 4);
        FbTableView msg;
        if (!msg.init(metaBuf, metaSz, rootOff)) {
            if (outError) *outError = "invalid Arrow IPC Message root";
            return false;
        }
        const uint8_t headerType = msg.scalar<uint8_t>(1, 0);
        const int64_t bodyLen = msg.scalar<int64_t>(3, 0);
        size_t headerPos = 0;
        if (!msg.followOffset(2, headerPos)) {
            if (outError) *outError = "missing Arrow IPC Message header";
            return false;
        }
        const size_t bodyOff = metaOff + metaSz;
        if (bodyLen < 0 || bodyOff + static_cast<size_t>(bodyLen) > size) {
            if (outError) *outError = "truncated Arrow IPC message body";
            return false;
        }

        if (headerType == 1) {
            if (!decodeArrowSchemaTable(metaBuf, metaSz, headerPos, schema, hasDictCol, outError)) {
                return false;
            }
            haveSchema = true;
            if (outMutable) {
                tbl = std::make_shared<Table>(schema.columns);
                tbl->setSharedDict(dict);
            }
        } else if (headerType == 2) {
            if (!haveSchema) return false;
            // For mmap zero-copy snapshots without remap, intern directly when dictionary starts empty;
            // for mutable tables, also keep remap.
            if (!decodeDictBatch(metaBuf, metaSz, headerPos, data + bodyOff,
                                 static_cast<size_t>(bodyLen), dict, &dictRemap, outError)) {
                return false;
            }
            haveDictRemap = !mmapOwner;
        } else if (headerType == 3) {
            if (!haveSchema) return false;
            if (!decodeRecordBatchInto(metaBuf, metaSz, headerPos, data + bodyOff,
                                       static_cast<size_t>(bodyLen), schema, dict,
                                       haveDictRemap ? &dictRemap : nullptr, mmapOwner,
                                       outSnapshot ? &frozenChunks : nullptr,
                                       tbl.get(), 1, outError)) {
                return false;
            }
        }
        pos = bodyOff + static_cast<size_t>(bodyLen);
    }

    if (!haveSchema) {
        if (outError) *outError = "Arrow IPC stream missing Schema message";
        return false;
    }
    if (outMutable) *outMutable = std::move(tbl);
    if (outSnapshot) {
        auto snap = std::make_shared<TableSnapshot>();
        snap->schema = schema;
        snap->dict = dict;
        snap->chunks = std::move(frozenChunks);
        snap->schemaHash = snap->schema.computeHash();
        snap->version = 1;
        snap->structureVersion = 1;
        for (const auto& fc : snap->chunks) snap->totalAliveRows += fc.aliveCount;
        *outSnapshot = std::move(snap);
    }
    return true;
}

}  // namespace

bool serializeArrowIpcStream(const TableSnapshot& snap,
                             std::vector<uint8_t>& outBytes,
                             std::string* outError) {
    (void)outError;
    outBytes.clear();
    emitArrowIpcMessages(snap, outBytes, nullptr, nullptr);
    const size_t eos = outBytes.size();
    outBytes.resize(eos + 8, 0);
    std::memcpy(outBytes.data() + eos, &kIpcContinuation, 4);
    return true;
}

bool deserializeArrowIpcStream(const uint8_t* data,
                               size_t size,
                               std::shared_ptr<Table>& outTable,
                               std::string* outError) {
    if (!data || size < 8) {
        if (outError) *outError = "empty Arrow IPC stream";
        return false;
    }
    return decodeArrowStreamMessages(data, size, nullptr, &outTable, nullptr, outError);
}

bool saveArrowIpcFile(const TableSnapshot& snap,
                      const std::string& path,
                      std::string* outError) {
    std::vector<uint8_t> buf;
    buf.reserve(64 + snap.rowCount() * 16);
    buf.insert(buf.end(), kArrowFileMagic, kArrowFileMagic + 6);
    buf.push_back(0);
    buf.push_back(0);  // "ARROW1\0\0" 8-byte header

    std::vector<IpcBlock> dictBlocks;
    std::vector<IpcBlock> batchBlocks;
    emitArrowIpcMessages(snap, buf, &dictBlocks, &batchBlocks);

    // Optional EOS before Footer (standard Arrow file writer emits 0xFFFFFFFF 0x00000000).
    const size_t eos = buf.size();
    buf.resize(eos + 8, 0);
    std::memcpy(buf.data() + eos, &kIpcContinuation, 4);

    // FlatBuffers Footer table.
    FbBuilder fb;
    const uint32_t schemaOff = encodeArrowSchema(fb, snap.schema);
    const uint32_t dictBlkOff = fb.createStructVector(dictBlocks.size(), 24, 8, [&]() {
        for (size_t i = dictBlocks.size(); i > 0; --i) {
            fb.pushScalar<int64_t>(dictBlocks[i - 1].bodyLength);
            fb.pushScalar<int32_t>(0);
            fb.pushScalar<int32_t>(dictBlocks[i - 1].metaDataLength);
            fb.pushScalar<int64_t>(dictBlocks[i - 1].offset);
        }
    });
    const uint32_t batchBlkOff = fb.createStructVector(batchBlocks.size(), 24, 8, [&]() {
        for (size_t i = batchBlocks.size(); i > 0; --i) {
            fb.pushScalar<int64_t>(batchBlocks[i - 1].bodyLength);
            fb.pushScalar<int32_t>(0);
            fb.pushScalar<int32_t>(batchBlocks[i - 1].metaDataLength);
            fb.pushScalar<int64_t>(batchBlocks[i - 1].offset);
        }
    });
    fb.startTable(4);
    fb.addFieldScalar<uint16_t>(0, kArrowMetaVersionV5, 0);
    fb.addFieldOffset(1, schemaOff);
    fb.addFieldOffset(2, dictBlkOff);
    fb.addFieldOffset(3, batchBlkOff);
    fb.finish(fb.endTable());

    const int32_t footerLen = static_cast<int32_t>(fb.size());
    buf.insert(buf.end(), fb.data(), fb.data() + fb.size());
    const size_t flPos = buf.size();
    buf.resize(flPos + 4 + 6, 0);
    std::memcpy(buf.data() + flPos, &footerLen, 4);
    std::memcpy(buf.data() + flPos + 4, kArrowFileMagic, 6);

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        if (outError) *outError = "failed to open Arrow IPC file for writing: " + path;
        return false;
    }
    ofs.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    if (!ofs) {
        if (outError) *outError = "failed writing Arrow IPC file: " + path;
        return false;
    }
    return true;
}

std::shared_ptr<Table> loadArrowIpcFile(const std::string& path, std::string* outError) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        if (outError) *outError = "failed to open Arrow IPC file: " + path;
        return nullptr;
    }
    const std::streamsize fsz = ifs.tellg();
    ifs.seekg(0);
    std::vector<uint8_t> buf(static_cast<size_t>(std::max<std::streamsize>(0, fsz)));
    if (fsz > 0 && !ifs.read(reinterpret_cast<char*>(buf.data()), fsz)) {
        if (outError) *outError = "failed reading Arrow IPC file: " + path;
        return nullptr;
    }
    if (buf.size() < 18 || std::memcmp(buf.data(), kArrowFileMagic, 6) != 0 ||
        std::memcmp(buf.data() + buf.size() - 6, kArrowFileMagic, 6) != 0) {
        if (outError) *outError = "invalid Arrow IPC file magic: " + path;
        return nullptr;
    }
    int32_t footerLen = 0;
    std::memcpy(&footerLen, buf.data() + buf.size() - 10, 4);
    const size_t streamEnd = buf.size() - 10 - static_cast<size_t>((std::max)(0, footerLen));
    std::shared_ptr<Table> tbl;
    if (!decodeArrowStreamMessages(buf.data() + 8, streamEnd - 8, nullptr, &tbl, nullptr, outError)) {
        return nullptr;
    }
    return tbl;
}

std::shared_ptr<const TableSnapshot> mmapArrowIpcFile(const std::string& path,
                                                      std::string* outError) {
    auto holder = mmapReadOnlyFile(path, outError);
    if (!holder) return nullptr;
    const uint8_t* p = holder->ptr;
    const size_t sz = holder->size;
    if (sz < 18 || std::memcmp(p, kArrowFileMagic, 6) != 0 ||
        std::memcmp(p + sz - 6, kArrowFileMagic, 6) != 0) {
        if (outError) *outError = "invalid Arrow IPC file magic: " + path;
        return nullptr;
    }
    int32_t footerLen = 0;
    std::memcpy(&footerLen, p + sz - 10, 4);
    if (footerLen <= 0 || static_cast<size_t>(footerLen) + 18 > sz) {
        if (outError) *outError = "corrupt Arrow IPC footer size";
        return nullptr;
    }
    const size_t streamEnd = sz - 10 - static_cast<size_t>(footerLen);
    std::shared_ptr<const TableSnapshot> snap;
    if (!decodeArrowStreamMessages(p + 8, streamEnd - 8, holder, nullptr, &snap, outError)) {
        return nullptr;
    }
    return snap;
}

}  // namespace brotable
