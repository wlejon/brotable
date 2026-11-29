// Columns as KernelBuffers (bro.kernel's buffers, brokernel::api): a chunk's
// column in place, a column packed into a new buffer, and a buffer read back
// into a column. A new GPU buffer is made on the thread's kernel device
// (brokernel::api::gpuDevice); without one, the buffer is the host's.

#include "table_internal.h"

#include <brokernel/api.h>
#include <brotable/table.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace brotable::api {

bool deviceAvailable() {
    const auto device = brokernel::api::gpuDevice();
    return device && device->available();
}

std::shared_ptr<brokernel::api::GpuBuffer> createDeviceBuffer(size_t bytes, std::string* err) {
    const auto device = brokernel::api::gpuDevice();
    if (!device || !device->available()) {
        if (err) *err = "no GPU device on this thread";
        return nullptr;
    }
    return device->createBuffer(bytes, err);
}

namespace {

using namespace brotable;

class TableChunkKernelBuffer final : public brokernel::api::GpuBuffer {
public:
    TableChunkKernelBuffer(std::shared_ptr<const ColumnChunk> col, size_t byteLen, bool writable)
        : col_(std::move(col)), byteLen_(byteLen), writable_(writable) {}

    uint64_t address() const override { return 0; }
    size_t bytes() const override { return byteLen_; }
    size_t capacity() const override { return col_ ? col_->fixedByteCapacity() : 0; }
    brokernel::api::BufferResidency residency() const override {
        return brokernel::api::BufferResidency::Host;
    }
    void* hostDataForCpu() override {
        return (writable_ && col_ && !col_->isMapped()) ? const_cast<uint8_t*>(col_->rawData()) : nullptr;
    }
    bool prepareForCpu(std::string*) override { return col_ != nullptr; }

    bool write(size_t offset, const void* data, size_t n, std::string* err) override {
        if (!writable_ || !col_ || col_->isMapped()) {
            if (err) *err = "read-only snapshot KernelBuffer";
            return false;
        }
        if (!col_ || offset > byteLen_ || n > (byteLen_ - offset)) {
            if (err) *err = "TableChunkKernelBuffer write out of bounds";
            return false;
        }
        if (n > 0) {
            std::memcpy(const_cast<uint8_t*>(col_->rawData()) + offset, data, n);
        }
        return true;
    }

    bool read(size_t offset, void* out, size_t n, std::string* err) override {
        if (!col_ || offset > byteLen_ || n > (byteLen_ - offset)) {
            if (err) *err = "TableChunkKernelBuffer read out of bounds";
            return false;
        }
        if (n > 0) {
            std::memcpy(out, col_->rawData() + offset, n);
        }
        return true;
    }

private:
    std::shared_ptr<const ColumnChunk> col_;
    size_t byteLen_ = 0;
    bool writable_ = false;
};

class HostOwnedKernelBuffer final : public brokernel::api::GpuBuffer {
public:
    explicit HostOwnedKernelBuffer(size_t byteLen) : data_(byteLen, 0) {}

    uint64_t address() const override { return 0; }
    size_t bytes() const override { return data_.size(); }
    size_t capacity() const override { return data_.size(); }
    brokernel::api::BufferResidency residency() const override {
        return brokernel::api::BufferResidency::Host;
    }
    void* hostDataForCpu() override { return data_.data(); }
    bool prepareForCpu(std::string*) override { return true; }

    bool write(size_t offset, const void* src, size_t n, std::string* err) override {
        if (offset > data_.size() || n > (data_.size() - offset)) {
            if (err) *err = "HostOwnedKernelBuffer write out of bounds";
            return false;
        }
        if (n > 0) std::memcpy(data_.data() + offset, src, n);
        return true;
    }

    bool read(size_t offset, void* out, size_t n, std::string* err) override {
        if (offset > data_.size() || n > (data_.size() - offset)) {
            if (err) *err = "HostOwnedKernelBuffer read out of bounds";
            return false;
        }
        if (n > 0) std::memcpy(out, data_.data() + offset, n);
        return true;
    }

    std::vector<uint8_t>& mutableBytes() { return data_; }

private:
    std::vector<uint8_t> data_;
};

Value packColumnToKernelBuffer(const TableSnapshot& snap, size_t colIdx, Value optsVal) {
    const ColType ct = snap.schema.columns[colIdx].type;
    if (ct == ColType::String) {
        return ev::throwTypeError("toKernelBuffer: string columns are variable-length");
    }
    const size_t elemBytes = colTypeElemSize(ct);
    const size_t totalBytes = snap.rowCount() * elemBytes;

    std::string residency = "host";
    if (ev::isObject(optsVal)) {
        Value r = ev::getProperty(optsVal, "residency");
        if (ev::isString(r)) residency = ev::toUtf8(r);
    }

    std::shared_ptr<brokernel::api::GpuBuffer> kb;
    std::string err;
    if (residency == "shared" || residency == "gpu") {
        kb = createDeviceBuffer(totalBytes, &err);
        if (!kb) return ev::throwError("toKernelBuffer: " + err);
        std::vector<uint8_t> packed(totalBytes);
        size_t dstOff = 0;
        for (const auto& fc : snap.chunks) {
            const uint8_t* raw = fc.columns[colIdx]->rawData();
            if (fc.allAlive()) {
                const size_t nbytes = static_cast<size_t>(fc.rowCount) * elemBytes;
                if (nbytes > 0) std::memcpy(packed.data() + dstOff, raw, nbytes);
                dstOff += nbytes;
            } else {
                for (uint32_t r = 0; r < fc.rowCount; ++r) {
                    if (fc.isAlive(r)) {
                        std::memcpy(packed.data() + dstOff, raw + static_cast<size_t>(r) * elemBytes, elemBytes);
                        dstOff += elemBytes;
                    }
                }
            }
        }
        if (totalBytes > 0 && !kb->write(0, packed.data(), totalBytes, &err)) {
            return ev::throwError("toKernelBuffer: " + err);
        }
        return brokernel::api::bufferValue(std::move(kb));
    }

    auto owned = std::make_shared<HostOwnedKernelBuffer>(totalBytes);
    uint8_t* dst = owned->mutableBytes().data();
    size_t dstOff = 0;
    for (const auto& fc : snap.chunks) {
        const uint8_t* raw = fc.columns[colIdx]->rawData();
        if (fc.allAlive()) {
            const size_t nbytes = static_cast<size_t>(fc.rowCount) * elemBytes;
            if (nbytes > 0) std::memcpy(dst + dstOff, raw, nbytes);
            dstOff += nbytes;
        } else {
            for (uint32_t r = 0; r < fc.rowCount; ++r) {
                if (fc.isAlive(r)) {
                    std::memcpy(dst + dstOff, raw + static_cast<size_t>(r) * elemBytes, elemBytes);
                    dstOff += elemBytes;
                }
            }
        }
    }
    return brokernel::api::bufferValue(std::move(owned));
}

Value readColumnFromKernelBuffer(Table& tbl, std::span<const Value> args) {
    bool chunkForm = false;
    size_t chunkIdx = 0;
    int colIdx = -1;
    std::shared_ptr<brokernel::api::GpuBuffer> kb;

    if (hasArg(args, 1) && (kb = brokernel::api::bufferOf(args[1])) != nullptr) {
        colIdx = resolveColumnArg(tbl.schema(), args[0]);
    } else if (hasArg(args, 2) && (kb = brokernel::api::bufferOf(args[2])) != nullptr) {
        chunkForm = true;
        chunkIdx = args[0].isNumber() ? static_cast<size_t>(std::max(0.0, args[0].asNumber())) : SIZE_MAX;
        colIdx = resolveColumnArg(tbl.schema(), args[1]);
    } else {
        return ev::throwTypeError("Table.readFromKernelBuffer: expects (col, kb) or (chunkIdx, col, kb)");
    }

    if (colIdx < 0 || static_cast<size_t>(colIdx) >= tbl.columnCount()) {
        return ev::throwRangeError("Table.readFromKernelBuffer: invalid column");
    }
    const size_t c = static_cast<size_t>(colIdx);
    const ColType ct = tbl.schema().columns[c].type;
    if (ct == ColType::String) {
        return ev::throwTypeError("Table.readFromKernelBuffer: string columns are variable-length");
    }
    const size_t elemBytes = colTypeElemSize(ct);
    const size_t totalKbBytes = kb->bytes();
    std::vector<uint8_t> hostBytes(totalKbBytes);
    std::string err;
    if (totalKbBytes > 0 && !kb->read(0, hostBytes.data(), totalKbBytes, &err)) {
        return ev::throwError("Table.readFromKernelBuffer: " + err);
    }

    if (chunkForm) {
        if (chunkIdx >= tbl.chunkCount()) {
            return ev::throwRangeError("Table.readFromKernelBuffer: chunk index out of bounds");
        }
        tbl.ensureChunkUnique(chunkIdx);
        TableChunk& ch = tbl.chunkMut(chunkIdx);
        const size_t availElems = totalKbBytes / elemBytes;
        const size_t copyCount = std::min<size_t>(availElems, ch.rowCount);
        if (copyCount > 0) {
            std::memcpy(ch.columns[c]->rawData(), hostBytes.data(), copyCount * elemBytes);
        }
        tbl.markChunkDirty(chunkIdx);
        tbl.notifyColumnUpdated(c);
        return ev::fromDouble(static_cast<double>(copyCount));
    }

    const size_t availElems = totalKbBytes / elemBytes;
    size_t srcIdx = 0;
    for (size_t ci = 0; ci < tbl.chunkCount() && srcIdx < availElems; ++ci) {
        const uint32_t rc = tbl.chunk(ci).rowCount;
        const uint32_t ac = tbl.chunk(ci).aliveCount;
        if (rc == 0 || ac == 0) continue;
        tbl.ensureChunkUnique(ci);
        TableChunk& ch = tbl.chunkMut(ci);
        uint8_t* dst = ch.columns[c]->rawData();
        if (ch.allAlive()) {
            const size_t n = std::min<size_t>(rc, availElems - srcIdx);
            std::memcpy(dst, hostBytes.data() + srcIdx * elemBytes, n * elemBytes);
            srcIdx += n;
        } else {
            for (uint32_t r = 0; r < rc && srcIdx < availElems; ++r) {
                if (ch.isAlive(r)) {
                    std::memcpy(dst + static_cast<size_t>(r) * elemBytes,
                                hostBytes.data() + srcIdx * elemBytes, elemBytes);
                    ++srcIdx;
                }
            }
        }
        tbl.markChunkDirty(ci);
    }
    tbl.notifyColumnUpdated(c);
    return ev::fromDouble(static_cast<double>(srcIdx));
}

}  // namespace

void attachTableKernelProto(ev::ObjectBuilder& proto) {
    proto.def("chunkKernelBuffer", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = tableOf(thisVal);
        if (!tbl) return ev::throwTypeError("Table.chunkKernelBuffer: invalid receiver");
        const size_t ci = hasArg(args, 0) ? static_cast<size_t>(std::max(0.0, args[0].asNumber())) : SIZE_MAX;
        if (ci >= tbl->chunkCount()) return ev::throwRangeError("Table.chunkKernelBuffer: chunk out of bounds");
        int col = hasArg(args, 1) ? resolveColumnArg(tbl->schema(), args[1]) : -1;
        if (col < 0) return ev::throwRangeError("Table.chunkKernelBuffer: invalid column");
        const ColType ct = tbl->schema().columns[static_cast<size_t>(col)].type;
        if (ct == ColType::String) return ev::throwTypeError("Table.chunkKernelBuffer: string columns unsupported");
        tbl->ensureChunkUnique(ci);
        const TableChunk& ch = tbl->chunk(ci);
        const size_t byteLen = static_cast<size_t>(ch.rowCount) * colTypeElemSize(ct);
        auto kb = std::make_shared<TableChunkKernelBuffer>(ch.columns[static_cast<size_t>(col)], byteLen, true);
        return brokernel::api::bufferValue(std::move(kb));
    });

    proto.def("toKernelBuffer", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = tableOf(thisVal);
        if (!tbl) return ev::throwTypeError("Table.toKernelBuffer: invalid receiver");
        int col = hasArg(args, 0) ? resolveColumnArg(tbl->schema(), args[0]) : -1;
        if (col < 0) return ev::throwRangeError("Table.toKernelBuffer: invalid column");
        return packColumnToKernelBuffer(*tbl->snapshot(), static_cast<size_t>(col), argAt(args, 1));
    });

    proto.def("readFromKernelBuffer", 3, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = tableOf(thisVal);
        if (!tbl) return ev::throwTypeError("Table.readFromKernelBuffer: invalid receiver");
        return readColumnFromKernelBuffer(*tbl, args);
    });
    attachTableGpuPackProto(proto);
}

void attachSnapshotKernelProto(ev::ObjectBuilder& proto) {
    proto.def("chunkKernelBuffer", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto snap = snapshotOf(thisVal);
        if (!snap) return ev::throwTypeError("TableSnapshot.chunkKernelBuffer: invalid receiver");
        const size_t ci = hasArg(args, 0) ? static_cast<size_t>(std::max(0.0, args[0].asNumber())) : SIZE_MAX;
        if (ci >= snap->chunks.size()) return ev::throwRangeError("TableSnapshot.chunkKernelBuffer: chunk out of bounds");
        int col = hasArg(args, 1) ? resolveColumnArg(snap->schema, args[1]) : -1;
        if (col < 0) return ev::throwRangeError("TableSnapshot.chunkKernelBuffer: invalid column");
        const ColType ct = snap->schema.columns[static_cast<size_t>(col)].type;
        if (ct == ColType::String) return ev::throwTypeError("TableSnapshot.chunkKernelBuffer: string columns unsupported");
        const auto& fc = snap->chunks[ci];
        const size_t byteLen = static_cast<size_t>(fc.rowCount) * colTypeElemSize(ct);
        auto kb = std::make_shared<TableChunkKernelBuffer>(fc.columns[static_cast<size_t>(col)], byteLen, false);
        return brokernel::api::bufferValue(std::move(kb));
    });

    proto.def("toKernelBuffer", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto snap = snapshotOf(thisVal);
        if (!snap) return ev::throwTypeError("TableSnapshot.toKernelBuffer: invalid receiver");
        int col = hasArg(args, 0) ? resolveColumnArg(snap->schema, args[0]) : -1;
        if (col < 0) return ev::throwRangeError("TableSnapshot.toKernelBuffer: invalid column");
        return packColumnToKernelBuffer(*snap, static_cast<size_t>(col), argAt(args, 1));
    });
    attachSnapshotGpuPackProto(proto);
}

}  // namespace brotable::api
