#include "brotable/table_timeline.h"

#include "brotable/table_io.h"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace brotable {

namespace {

constexpr char kTimelineMagic[4] = {'B', 'R', 'T', 'L'};
constexpr uint32_t kTimelineFormatVersion = 1;

bool scalarEqual(const ScalarValue& a, const ScalarValue& b) {
    if (a.isNull && b.isNull) return true;
    if (a.isNull != b.isNull || a.type != b.type) return false;
    switch (a.type) {
        case ColType::I32:
        case ColType::I64:
        case ColType::Bool:
            return a.i64 == b.i64;
        case ColType::U32:
        case ColType::U64:
        case ColType::Dict:
            return a.u64 == b.u64 && a.str == b.str;
        case ColType::F32:
        case ColType::F64:
            return a.f64 == b.f64;
        case ColType::String:
            return a.str == b.str;
    }
    return false;
}

void writeU8(std::vector<uint8_t>& buf, uint8_t v) { buf.push_back(v); }
void writeU32(std::vector<uint8_t>& buf, uint32_t v) {
    size_t off = buf.size();
    buf.resize(off + 4);
    std::memcpy(buf.data() + off, &v, 4);
}
void writeU64(std::vector<uint8_t>& buf, uint64_t v) {
    size_t off = buf.size();
    buf.resize(off + 8);
    std::memcpy(buf.data() + off, &v, 8);
}
void writeI64(std::vector<uint8_t>& buf, int64_t v) {
    uint64_t u = 0;
    std::memcpy(&u, &v, 8);
    writeU64(buf, u);
}
void writeF64(std::vector<uint8_t>& buf, double v) {
    uint64_t u = 0;
    std::memcpy(&u, &v, 8);
    writeU64(buf, u);
}
void writeString(std::vector<uint8_t>& buf, const std::string& s) {
    writeU32(buf, static_cast<uint32_t>(s.size()));
    buf.insert(buf.end(), s.begin(), s.end());
}
void writeScalar(std::vector<uint8_t>& buf, const ScalarValue& v) {
    writeU8(buf, static_cast<uint8_t>(v.type));
    writeU8(buf, v.isNull ? 1 : 0);
    writeI64(buf, v.i64);
    writeU64(buf, v.u64);
    writeF64(buf, v.f64);
    writeString(buf, v.str);
}

bool readBytes(const uint8_t* data, size_t size, size_t& off, void* dst, size_t n) {
    if (n > size - off) return false;
    if (n > 0) std::memcpy(dst, data + off, n);
    off += n;
    return true;
}
bool readU8(const uint8_t* data, size_t size, size_t& off, uint8_t& out) {
    return readBytes(data, size, off, &out, 1);
}
bool readU32(const uint8_t* data, size_t size, size_t& off, uint32_t& out) {
    return readBytes(data, size, off, &out, 4);
}
bool readU64(const uint8_t* data, size_t size, size_t& off, uint64_t& out) {
    return readBytes(data, size, off, &out, 8);
}
bool readI64(const uint8_t* data, size_t size, size_t& off, int64_t& out) {
    return readBytes(data, size, off, &out, 8);
}
bool readF64(const uint8_t* data, size_t size, size_t& off, double& out) {
    return readBytes(data, size, off, &out, 8);
}
bool readString(const uint8_t* data, size_t size, size_t& off, std::string& out) {
    uint32_t len = 0;
    if (!readU32(data, size, off, len) || len > size - off) return false;
    out.assign(reinterpret_cast<const char*>(data + off), len);
    off += len;
    return true;
}
bool readScalar(const uint8_t* data, size_t size, size_t& off, ScalarValue& out) {
    uint8_t t = 0, n = 0;
    if (!readU8(data, size, off, t) || !readU8(data, size, off, n)) return false;
    out.type = static_cast<ColType>(t);
    out.isNull = (n != 0);
    if (!readI64(data, size, off, out.i64) ||
        !readU64(data, size, off, out.u64) ||
        !readF64(data, size, off, out.f64) ||
        !readString(data, size, off, out.str)) {
        return false;
    }
    return true;
}

void applyDeltaForward(Table& tbl, const TickDelta& d) {
    for (const auto& rec : d.appended) {
        tbl.restoreRow(rec.loc, rec.values);
    }
    for (const auto& mut : d.updated) {
        tbl.updateCell(mut.loc, mut.colIdx, mut.newValue);
    }
    for (const auto& rec : d.removed) {
        tbl.removeRow(rec.loc);
    }
}

void applyDeltaBackward(Table& tbl, const TickDelta& d) {
    for (auto it = d.removed.rbegin(); it != d.removed.rend(); ++it) {
        tbl.restoreRow(it->loc, it->values);
    }
    for (auto it = d.updated.rbegin(); it != d.updated.rend(); ++it) {
        tbl.updateCell(it->loc, it->colIdx, it->oldValue);
    }
    for (auto it = d.appended.rbegin(); it != d.appended.rend(); ++it) {
        tbl.removeRow(it->loc);
    }
}

TimelineDiff diffTwoSnapshots(const TableSnapshot& a, const TableSnapshot& b,
                              int64_t fromTick, int64_t toTick) {
    TimelineDiff d;
    d.fromTick = fromTick;
    d.toTick = toTick;
    const size_t nChunks = std::max(a.chunks.size(), b.chunks.size());
    const size_t nCols = std::min(a.columnCount(), b.columnCount());
    for (size_t ci = 0; ci < nChunks; ++ci) {
        const TableSnapshot::FrozenChunk* fa = ci < a.chunks.size() ? &a.chunks[ci] : nullptr;
        const TableSnapshot::FrozenChunk* fb = ci < b.chunks.size() ? &b.chunks[ci] : nullptr;
        // O(1) COW fast-skip when both snapshots share the exact same unmodified chunk version.
        if (fa && fb && fa->chunkId == fb->chunkId && fa->dirtyVersion == fb->dirtyVersion) {
            continue;
        }
        const uint32_t maxRows = std::max(fa ? fa->rowCount : 0u, fb ? fb->rowCount : 0u);
        for (uint32_t r = 0; r < maxRows; ++r) {
            const bool aliveA = fa && fa->isAlive(r);
            const bool aliveB = fb && fb->isAlive(r);
            RowLoc loc{static_cast<uint32_t>(ci), r};
            if (!aliveA && aliveB) {
                RowRecord rec;
                rec.loc = loc;
                rec.values.reserve(nCols);
                for (size_t c = 0; c < nCols; ++c) {
                    rec.values.push_back(b.getCell(c, loc.chunkIdx, r));
                }
                d.added.push_back(std::move(rec));
            } else if (aliveA && !aliveB) {
                RowRecord rec;
                rec.loc = loc;
                rec.values.reserve(nCols);
                for (size_t c = 0; c < nCols; ++c) {
                    rec.values.push_back(a.getCell(c, loc.chunkIdx, r));
                }
                d.removed.push_back(std::move(rec));
            } else if (aliveA && aliveB) {
                for (size_t c = 0; c < nCols; ++c) {
                    ScalarValue va = a.getCell(c, loc.chunkIdx, r);
                    ScalarValue vb = b.getCell(c, loc.chunkIdx, r);
                    if (!scalarEqual(va, vb)) {
                        d.modified.push_back(CellMutation{loc, c, std::move(va), std::move(vb)});
                    }
                }
            }
        }
    }
    return d;
}

}  // namespace

TableTimeline::TableTimeline(std::shared_ptr<Table> table, TimelineOptions opts)
    : liveTable_(std::move(table)), opts_(opts) {
    if (opts_.keyframeInterval == 0) opts_.keyframeInterval = 1;
    if (liveTable_) {
        lastCommittedSnap_ = liveTable_->snapshot();
    }
}

RowLoc TableTimeline::appendRow(std::span<const ScalarValue> values) {
    if (!liveTable_) return RowLoc{};
    RowLoc loc = liveTable_->appendRow(values);
    RowRecord rec;
    rec.loc = loc;
    rec.values.assign(values.begin(), values.end());
    staged_.appended.push_back(std::move(rec));
    return loc;
}

bool TableTimeline::updateCell(RowLoc loc, size_t colIdx, const ScalarValue& value) {
    if (!liveTable_ || colIdx >= liveTable_->columnCount()) return false;
    ScalarValue oldVal = liveTable_->getCell(loc, colIdx);
    if (!liveTable_->updateCell(loc, colIdx, value)) return false;
    staged_.updated.push_back(CellMutation{loc, colIdx, std::move(oldVal), value});
    return true;
}

bool TableTimeline::removeRow(RowLoc loc) {
    if (!liveTable_) return false;
    const size_t nCols = liveTable_->columnCount();
    RowRecord oldRec;
    oldRec.loc = loc;
    oldRec.values.reserve(nCols);
    for (size_t c = 0; c < nCols; ++c) {
        oldRec.values.push_back(liveTable_->getCell(loc, c));
    }
    if (!liveTable_->removeRow(loc)) return false;
    staged_.removed.push_back(std::move(oldRec));
    return true;
}

bool TableTimeline::commit(int64_t tick, std::string tag) {
    if (!liveTable_) return false;
    if (!entries_.empty() && tick < entries_.back().tick) return false;

    TickDelta entry = std::move(staged_);
    staged_ = TickDelta{};
    entry.tick = tick;
    entry.tableVersion = liveTable_->version();
    entry.tag = std::move(tag);

    size_t sinceKf = 0;
    for (auto it = entries_.rbegin(); it != entries_.rend() && sinceKf < opts_.keyframeInterval; ++it) {
        if (it->isKeyframe && it->keyframe) break;
        ++sinceKf;
    }
    const bool needKeyframe = entries_.empty() || (sinceKf + 1 >= opts_.keyframeInterval);
    if (needKeyframe) {
        entry.isKeyframe = true;
        entry.keyframe = liveTable_->snapshot();
    }
    lastCommittedSnap_ = liveTable_->snapshot();
    entries_.push_back(std::move(entry));
    enforceWindowLimit();
    scrubIdx_ = SIZE_MAX;
    scrubTable_.reset();
    scrubSnap_.reset();
    return true;
}

bool TableTimeline::commitSnapshot(int64_t tick, std::string tag) {
    if (!liveTable_) return false;
    if (!entries_.empty() && tick < entries_.back().tick) return false;

    auto curSnap = liveTable_->snapshot();
    TickDelta entry;
    entry.tick = tick;
    entry.tableVersion = curSnap->version;
    entry.tag = std::move(tag);

    size_t sinceKf = 0;
    for (auto it = entries_.rbegin(); it != entries_.rend() && sinceKf < opts_.keyframeInterval; ++it) {
        if (it->isKeyframe && it->keyframe) break;
        ++sinceKf;
    }
    const bool needKeyframe = entries_.empty() || !lastCommittedSnap_ ||
                              (sinceKf + 1 >= opts_.keyframeInterval);
    if (needKeyframe) {
        entry.isKeyframe = true;
        entry.keyframe = curSnap;
    }
    if (lastCommittedSnap_) {
        TimelineDiff d = diffTwoSnapshots(*lastCommittedSnap_, *curSnap,
                                          entries_.empty() ? tick : entries_.back().tick, tick);
        entry.appended = std::move(d.added);
        entry.updated = std::move(d.modified);
        entry.removed = std::move(d.removed);
    }
    lastCommittedSnap_ = curSnap;
    staged_ = TickDelta{};
    entries_.push_back(std::move(entry));
    enforceWindowLimit();
    scrubIdx_ = SIZE_MAX;
    scrubTable_.reset();
    scrubSnap_.reset();
    return true;
}

void TableTimeline::enforceWindowLimit() {
    if (opts_.maxTicks == 0 || entries_.size() <= opts_.maxTicks) return;
    std::shared_ptr<Table> rollTbl;
    while (entries_.size() > opts_.maxTicks) {
        if (entries_.size() > 1 && (!entries_[1].isKeyframe || !entries_[1].keyframe)) {
            if (!rollTbl) {
                if (entries_[0].isKeyframe && entries_[0].keyframe) {
                    rollTbl = Table::fromSnapshot(*entries_[0].keyframe);
                } else {
                    size_t kfIdx = SIZE_MAX;
                    for (size_t i = 0; i < entries_.size(); ++i) {
                        if (entries_[i].isKeyframe && entries_[i].keyframe) {
                            kfIdx = i;
                            break;
                        }
                    }
                    if (kfIdx != SIZE_MAX) {
                        rollTbl = Table::fromSnapshot(*entries_[kfIdx].keyframe);
                        for (size_t i = kfIdx; i > 0; --i) {
                            applyDeltaBackward(*rollTbl, entries_[i]);
                        }
                    }
                }
            }
            if (rollTbl) {
                applyDeltaForward(*rollTbl, entries_[1]);
                entries_[1].isKeyframe = true;
                entries_[1].keyframe = rollTbl->snapshot();
            }
        } else if (entries_.size() > 1 && entries_[1].isKeyframe && entries_[1].keyframe) {
            rollTbl.reset();
        }
        entries_.pop_front();
    }
}

const TickDelta* TableTimeline::deltaAtIndex(size_t index) const {
    return index < entries_.size() ? &entries_[index] : nullptr;
}

ptrdiff_t TableTimeline::resolveTickIndex(int64_t tick) const {
    if (entries_.empty() || tick < entries_.front().tick) return -1;
    auto it = std::upper_bound(entries_.begin(), entries_.end(), tick,
                               [](int64_t t, const TickDelta& d) { return t < d.tick; });
    if (it == entries_.begin()) return -1;
    --it;
    return static_cast<ptrdiff_t>(it - entries_.begin());
}

const TickDelta* TableTimeline::findTick(int64_t tick) const {
    ptrdiff_t idx = resolveTickIndex(tick);
    if (idx < 0) return nullptr;
    return &entries_[static_cast<size_t>(idx)];
}

void TableTimeline::ensureScrubAt(size_t targetIdx) {
    if (targetIdx >= entries_.size()) return;
    if (scrubTable_ && scrubIdx_ == targetIdx) return;

    // Try incremental step from current scrub cursor if no intermediate entry lacks reverse data.
    if (scrubTable_ && scrubIdx_ != SIZE_MAX) {
        if (scrubIdx_ < targetIdx) {
            // Check whether a closer keyframe exists between scrubIdx_ and targetIdx.
            size_t dist = targetIdx - scrubIdx_;
            size_t bestKf = SIZE_MAX;
            for (size_t i = targetIdx; i > scrubIdx_; --i) {
                if (entries_[i].isKeyframe && entries_[i].keyframe) {
                    bestKf = i;
                    break;
                }
            }
            if (bestKf == SIZE_MAX || (targetIdx - bestKf) >= dist) {
                for (size_t i = scrubIdx_ + 1; i <= targetIdx; ++i) {
                    if (entries_[i].isKeyframe && entries_[i].keyframe) {
                        scrubTable_ = Table::fromSnapshot(*entries_[i].keyframe);
                    } else {
                        applyDeltaForward(*scrubTable_, entries_[i]);
                    }
                }
                scrubIdx_ = targetIdx;
                scrubSnap_ = scrubTable_->snapshot();
                return;
            }
        } else if (scrubIdx_ > targetIdx) {
            for (size_t i = scrubIdx_; i > targetIdx; --i) {
                applyDeltaBackward(*scrubTable_, entries_[i]);
            }
            scrubIdx_ = targetIdx;
            scrubSnap_ = scrubTable_->snapshot();
            return;
        }
    }

    // Find nearest keyframe <= targetIdx.
    size_t kfIdx = targetIdx;
    while (kfIdx > 0 && !(entries_[kfIdx].isKeyframe && entries_[kfIdx].keyframe)) {
        --kfIdx;
    }
    if (entries_[kfIdx].isKeyframe && entries_[kfIdx].keyframe) {
        scrubTable_ = Table::fromSnapshot(*entries_[kfIdx].keyframe);
        for (size_t i = kfIdx + 1; i <= targetIdx; ++i) {
            applyDeltaForward(*scrubTable_, entries_[i]);
        }
        scrubIdx_ = targetIdx;
        scrubSnap_ = scrubTable_->snapshot();
    }
}

std::shared_ptr<const TableSnapshot> TableTimeline::snapshotAt(int64_t tick) {
    ptrdiff_t idx = resolveTickIndex(tick);
    if (idx < 0) return nullptr;
    ensureScrubAt(static_cast<size_t>(idx));
    return scrubSnap_;
}

std::shared_ptr<Table> TableTimeline::materializeAt(int64_t tick) {
    auto snap = snapshotAt(tick);
    return snap ? Table::fromSnapshot(*snap) : nullptr;
}

TimelineDiff TableTimeline::diff(int64_t fromTick, int64_t toTick) {
    auto snapA = snapshotAt(fromTick);
    auto snapB = snapshotAt(toTick);
    if (!snapA || !snapB) return TimelineDiff{fromTick, toTick, {}, {}, {}};
    return diffTwoSnapshots(*snapA, *snapB, fromTick, toTick);
}

bool TableTimeline::saveToFile(const std::string& path, std::string* outError) const {
    std::vector<uint8_t> buf;
    buf.insert(buf.end(), kTimelineMagic, kTimelineMagic + 4);
    writeU32(buf, kTimelineFormatVersion);
    writeU32(buf, opts_.keyframeInterval);
    writeU64(buf, opts_.maxTicks);
    writeU64(buf, entries_.size());

    for (const auto& e : entries_) {
        writeI64(buf, e.tick);
        writeU64(buf, e.tableVersion);
        writeString(buf, e.tag);
        writeU8(buf, (e.isKeyframe && e.keyframe) ? 1 : 0);
        if (e.isKeyframe && e.keyframe) {
            auto blob = serializeSnapshotBytes(*e.keyframe, SaveOptions{true});
            writeU64(buf, blob.size());
            buf.insert(buf.end(), blob.begin(), blob.end());
        }
        writeU32(buf, static_cast<uint32_t>(e.appended.size()));
        for (const auto& rec : e.appended) {
            writeU32(buf, rec.loc.chunkIdx);
            writeU32(buf, rec.loc.rowIdx);
            writeU32(buf, static_cast<uint32_t>(rec.values.size()));
            for (const auto& v : rec.values) writeScalar(buf, v);
        }
        writeU32(buf, static_cast<uint32_t>(e.updated.size()));
        for (const auto& mut : e.updated) {
            writeU32(buf, mut.loc.chunkIdx);
            writeU32(buf, mut.loc.rowIdx);
            writeU64(buf, mut.colIdx);
            writeScalar(buf, mut.oldValue);
            writeScalar(buf, mut.newValue);
        }
        writeU32(buf, static_cast<uint32_t>(e.removed.size()));
        for (const auto& rec : e.removed) {
            writeU32(buf, rec.loc.chunkIdx);
            writeU32(buf, rec.loc.rowIdx);
            writeU32(buf, static_cast<uint32_t>(rec.values.size()));
            for (const auto& v : rec.values) writeScalar(buf, v);
        }
    }

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        if (outError) *outError = "failed to open timeline file for writing: " + path;
        return false;
    }
    ofs.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    if (!ofs) {
        if (outError) *outError = "failed writing timeline file: " + path;
        return false;
    }
    return true;
}

std::shared_ptr<TableTimeline> TableTimeline::loadFromFile(const std::string& path,
                                                           std::string* outError) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        if (outError) *outError = "failed to open timeline file: " + path;
        return nullptr;
    }
    const std::streamsize fsz = ifs.tellg();
    ifs.seekg(0);
    std::vector<uint8_t> buf(static_cast<size_t>(std::max<std::streamsize>(0, fsz)));
    if (fsz > 0 && !ifs.read(reinterpret_cast<char*>(buf.data()), fsz)) {
        if (outError) *outError = "failed reading timeline file: " + path;
        return nullptr;
    }

    const uint8_t* p = buf.data();
    const size_t sz = buf.size();
    size_t off = 0;
    char magic[4]{};
    uint32_t ver = 0;
    TimelineOptions opts;
    uint64_t maxTicksU64 = 0, entryCount = 0;
    if (!readBytes(p, sz, off, magic, 4) || std::memcmp(magic, kTimelineMagic, 4) != 0 ||
        !readU32(p, sz, off, ver) || ver != kTimelineFormatVersion ||
        !readU32(p, sz, off, opts.keyframeInterval) ||
        !readU64(p, sz, off, maxTicksU64) ||
        !readU64(p, sz, off, entryCount)) {
        if (outError) *outError = "corrupt timeline header";
        return nullptr;
    }
    opts.maxTicks = static_cast<size_t>(maxTicksU64);

    auto tl = std::shared_ptr<TableTimeline>(new TableTimeline());
    tl->opts_ = opts;
    for (uint64_t ei = 0; ei < entryCount; ++ei) {
        TickDelta e;
        uint8_t hasKf = 0;
        if (!readI64(p, sz, off, e.tick) ||
            !readU64(p, sz, off, e.tableVersion) ||
            !readString(p, sz, off, e.tag) ||
            !readU8(p, sz, off, hasKf)) {
            if (outError) *outError = "corrupt timeline entry header";
            return nullptr;
        }
        e.isKeyframe = (hasKf != 0);
        if (e.isKeyframe) {
            uint64_t blobSz = 0;
            if (!readU64(p, sz, off, blobSz) || blobSz > sz - off) {
                if (outError) *outError = "corrupt timeline keyframe size";
                return nullptr;
            }
            std::string err;
            auto ktbl = deserializeTableBytes(p + off, static_cast<size_t>(blobSz), &err);
            off += static_cast<size_t>(blobSz);
            if (!ktbl) {
                if (outError) *outError = "corrupt keyframe payload: " + err;
                return nullptr;
            }
            e.keyframe = ktbl->snapshot();
        }
        auto readRecords = [&](std::vector<RowRecord>& outVec) -> bool {
            uint32_t cnt = 0;
            if (!readU32(p, sz, off, cnt)) return false;
            outVec.resize(cnt);
            for (uint32_t i = 0; i < cnt; ++i) {
                uint32_t vc = 0;
                if (!readU32(p, sz, off, outVec[i].loc.chunkIdx) ||
                    !readU32(p, sz, off, outVec[i].loc.rowIdx) ||
                    !readU32(p, sz, off, vc)) {
                    return false;
                }
                outVec[i].values.resize(vc);
                for (uint32_t j = 0; j < vc; ++j) {
                    if (!readScalar(p, sz, off, outVec[i].values[j])) return false;
                }
            }
            return true;
        };
        if (!readRecords(e.appended)) {
            if (outError) *outError = "corrupt timeline appended records";
            return nullptr;
        }
        uint32_t upCnt = 0;
        if (!readU32(p, sz, off, upCnt)) return nullptr;
        e.updated.resize(upCnt);
        for (uint32_t i = 0; i < upCnt; ++i) {
            uint64_t colIdx64 = 0;
            if (!readU32(p, sz, off, e.updated[i].loc.chunkIdx) ||
                !readU32(p, sz, off, e.updated[i].loc.rowIdx) ||
                !readU64(p, sz, off, colIdx64) ||
                !readScalar(p, sz, off, e.updated[i].oldValue) ||
                !readScalar(p, sz, off, e.updated[i].newValue)) {
                if (outError) *outError = "corrupt timeline update records";
                return nullptr;
            }
            e.updated[i].colIdx = static_cast<size_t>(colIdx64);
        }
        if (!readRecords(e.removed)) {
            if (outError) *outError = "corrupt timeline removed records";
            return nullptr;
        }
        tl->entries_.push_back(std::move(e));
    }

    if (!tl->entries_.empty()) {
        tl->liveTable_ = tl->materializeAt(tl->maxTick());
        tl->lastCommittedSnap_ = tl->liveTable_ ? tl->liveTable_->snapshot() : nullptr;
    }
    return tl;
}

}  // namespace brotable
