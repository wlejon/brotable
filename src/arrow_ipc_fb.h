#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace brotable::ipc_detail {

// Minimal reverse-growing FlatBuffers encoder for Arrow IPC Schema, DictionaryBatch,
// RecordBatch, Message, and Footer tables.
class FbBuilder {
public:
    FbBuilder() : buf_(1024, 0), head_(1024) {}

    size_t curSize() const { return buf_.size() - head_; }
    const uint8_t* data() const { return buf_.data() + head_; }
    size_t size() const { return buf_.size() - head_; }

    void prep(size_t elemSize, size_t additionalBytes) {
        if (elemSize > minAlign_) minAlign_ = elemSize;
        const size_t alignBytes = (~(curSize() + additionalBytes) + 1) & (elemSize - 1);
        ensure(alignBytes + elemSize + additionalBytes);
        head_ -= alignBytes;
        std::memset(buf_.data() + head_, 0, alignBytes);
    }

    template <typename T>
    void pushScalar(T v) {
        prep(sizeof(T), 0);
        head_ -= sizeof(T);
        std::memcpy(buf_.data() + head_, &v, sizeof(T));
    }

    uint32_t createString(std::string_view s) {
        prep(4, s.size() + 1);
        head_ -= (s.size() + 1);
        if (!s.empty()) std::memcpy(buf_.data() + head_, s.data(), s.size());
        buf_[head_ + s.size()] = '\0';
        pushScalar<uint32_t>(static_cast<uint32_t>(s.size()));
        return static_cast<uint32_t>(curSize());
    }

    uint32_t createOffsetVector(const std::vector<uint32_t>& offs) {
        prep(4, offs.size() * 4);
        for (size_t i = offs.size(); i > 0; --i) pushOffset(offs[i - 1]);
        pushScalar<uint32_t>(static_cast<uint32_t>(offs.size()));
        return static_cast<uint32_t>(curSize());
    }

    template <typename Fn>
    uint32_t createStructVector(size_t count, size_t structSize, size_t align, Fn&& emitBackwards) {
        prep(align > 4 ? align : 4, count * structSize);
        emitBackwards();
        pushScalar<uint32_t>(static_cast<uint32_t>(count));
        return static_cast<uint32_t>(curSize());
    }

    void startTable(size_t maxSlots) {
        slots_.assign(maxSlots, 0);
        objStart_ = curSize();
    }

    template <typename T>
    void addFieldScalar(size_t slot, T val, T def) {
        if (val == def) return;
        pushScalar<T>(val);
        slots_[slot] = static_cast<uint32_t>(curSize());
    }

    void addFieldOffset(size_t slot, uint32_t targetOff) {
        if (targetOff == 0) return;
        pushOffset(targetOff);
        slots_[slot] = static_cast<uint32_t>(curSize());
    }

    uint32_t endTable() {
        prep(4, 0);
        head_ -= 4;
        const uint32_t tableOff = static_cast<uint32_t>(curSize());
        std::memset(buf_.data() + head_, 0, 4);

        uint16_t numFields = static_cast<uint16_t>(slots_.size());
        while (numFields > 0 && slots_[numFields - 1] == 0) --numFields;
        const uint16_t vtableBytes = static_cast<uint16_t>(4 + 2 * numFields);
        const uint16_t objBytes = static_cast<uint16_t>(tableOff - objStart_);

        std::vector<uint16_t> vt(2 + numFields, 0);
        vt[0] = vtableBytes;
        vt[1] = objBytes;
        for (uint16_t i = 0; i < numFields; ++i) {
            if (slots_[i] != 0) vt[2 + i] = static_cast<uint16_t>(tableOff - slots_[i]);
        }
        prep(2, vtableBytes);
        head_ -= vtableBytes;
        std::memcpy(buf_.data() + head_, vt.data(), vtableBytes);
        const uint32_t vtOff = static_cast<uint32_t>(curSize());
        const int32_t soffset = static_cast<int32_t>(vtOff - tableOff);
        const size_t tableIdx = buf_.size() - tableOff;
        std::memcpy(buf_.data() + tableIdx, &soffset, 4);
        return tableOff;
    }

    void finish(uint32_t rootTableOff) {
        prep(minAlign_ > 8 ? minAlign_ : 8, 4);
        pushOffset(rootTableOff);
    }

private:
    void pushOffset(uint32_t targetOff) {
        prep(4, 0);
        const uint32_t refOff = static_cast<uint32_t>(curSize() + 4);
        const uint32_t rel = refOff - targetOff;
        head_ -= 4;
        std::memcpy(buf_.data() + head_, &rel, 4);
    }

    void ensure(size_t extra) {
        if (head_ >= extra) return;
        const size_t used = curSize();
        size_t newCap = std::max(buf_.size() * 2, used + extra + 256);
        std::vector<uint8_t> nb(newCap, 0);
        if (used > 0) std::memcpy(nb.data() + (newCap - used), buf_.data() + head_, used);
        head_ = newCap - used;
        buf_.swap(nb);
    }

    std::vector<uint8_t> buf_;
    size_t head_ = 0;
    size_t minAlign_ = 8;
    size_t objStart_ = 0;
    std::vector<uint32_t> slots_;
};

// Minimal FlatBuffers reader for Arrow IPC Schema, DictionaryBatch, RecordBatch, Message, Footer.
struct FbTableView {
    const uint8_t* base = nullptr;
    size_t size = 0;
    size_t tablePos = 0;
    const uint8_t* vt = nullptr;
    uint16_t vtBytes = 0;

    bool init(const uint8_t* b, size_t sz, size_t pos) {
        base = b;
        size = sz;
        tablePos = pos;
        if (pos + 4 > sz) return false;
        int32_t soff = 0;
        std::memcpy(&soff, b + pos, 4);
        if (soff <= 0 || static_cast<size_t>(soff) > pos) return false;
        const size_t vtPos = pos - static_cast<size_t>(soff);
        if (vtPos + 4 > sz) return false;
        vt = b + vtPos;
        std::memcpy(&vtBytes, vt, 2);
        return vtBytes >= 4 && vtPos + vtBytes <= sz;
    }

    uint16_t fieldOff(size_t slot) const {
        const size_t idx = 4 + slot * 2;
        if (idx + 2 > vtBytes) return 0;
        uint16_t foff = 0;
        std::memcpy(&foff, vt + idx, 2);
        return foff;
    }

    template <typename T>
    T scalar(size_t slot, T def) const {
        const uint16_t fo = fieldOff(slot);
        if (fo == 0 || tablePos + fo + sizeof(T) > size) return def;
        T v{};
        std::memcpy(&v, base + tablePos + fo, sizeof(T));
        return v;
    }

    bool followOffset(size_t slot, size_t& outPos) const {
        const uint16_t fo = fieldOff(slot);
        if (fo == 0 || tablePos + fo + 4 > size) return false;
        uint32_t rel = 0;
        std::memcpy(&rel, base + tablePos + fo, 4);
        if (rel == 0 || tablePos + fo + rel > size) return false;
        outPos = tablePos + fo + rel;
        return true;
    }

    std::string readString(size_t slot) const {
        size_t pos = 0;
        if (!followOffset(slot, pos) || pos + 4 > size) return {};
        uint32_t len = 0;
        std::memcpy(&len, base + pos, 4);
        if (pos + 4 + len > size) return {};
        return std::string(reinterpret_cast<const char*>(base + pos + 4), len);
    }

    bool readVectorHeader(size_t slot, size_t& dataPos, uint32_t& count) const {
        size_t pos = 0;
        if (!followOffset(slot, pos) || pos + 4 > size) return false;
        std::memcpy(&count, base + pos, 4);
        dataPos = pos + 4;
        return true;
    }
};

}  // namespace brotable::ipc_detail
