#pragma once

#include "brotable/table.h"
#include "brotable/table_types.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace brotable {

struct TimelineOptions {
    uint32_t keyframeInterval = 64;  // Capture full COW keyframe every N commits (>= 1)
    size_t maxTicks = 0;             // 0 = unbounded, >0 = ring-buffer window keeping newest N ticks
};

struct CellMutation {
    RowLoc loc{};
    size_t colIdx = 0;
    ScalarValue oldValue;
    ScalarValue newValue;
};

struct RowRecord {
    RowLoc loc{};
    std::vector<ScalarValue> values;
};

struct TickDelta {
    int64_t tick = 0;
    uint64_t tableVersion = 0;
    std::string tag;
    bool isKeyframe = false;
    std::shared_ptr<const TableSnapshot> keyframe;
    std::vector<RowRecord> appended;
    std::vector<CellMutation> updated;
    std::vector<RowRecord> removed;
};

struct TimelineDiff {
    int64_t fromTick = 0;
    int64_t toTick = 0;
    std::vector<RowRecord> added;
    std::vector<RowRecord> removed;
    std::vector<CellMutation> modified;
};

/// Records sparse row/cell deltas and periodic COW keyframes over a live Table,
/// supporting fast forward/backward playback scrubbing, diffs, and binary persistence.
class TableTimeline {
public:
    explicit TableTimeline(std::shared_ptr<Table> table, TimelineOptions opts = {});

    const std::shared_ptr<Table>& liveTable() const { return liveTable_; }
    const TimelineOptions& options() const { return opts_; }

    /// Tracked mutation helpers that apply changes to `liveTable` and stage deltas
    /// for the next `commit()`.
    RowLoc appendRow(std::span<const ScalarValue> values);
    bool updateCell(RowLoc loc, size_t colIdx, const ScalarValue& value);
    bool removeRow(RowLoc loc);

    /// Finalizes staged mutations as tick `tick` (monotonically non-decreasing).
    bool commit(int64_t tick, std::string tag = {});

    /// Captures a tick by diffing `liveTable->snapshot()` against the previous committed
    /// snapshot (useful after bulk batch inserts, JIT updates, or streaming drains).
    bool commitSnapshot(int64_t tick, std::string tag = {});

    size_t tickCount() const { return entries_.size(); }
    int64_t minTick() const { return entries_.empty() ? 0 : entries_.front().tick; }
    int64_t maxTick() const { return entries_.empty() ? 0 : entries_.back().tick; }
    const TickDelta* deltaAtIndex(size_t index) const;
    const TickDelta* findTick(int64_t tick) const;

    /// Returns a fresh mutable Table reconstructed at the latest state <= `tick`.
    std::shared_ptr<Table> materializeAt(int64_t tick);

    /// Returns an immutable snapshot at the latest state <= `tick` (uses scrub cache).
    std::shared_ptr<const TableSnapshot> snapshotAt(int64_t tick);

    /// Computes added/removed rows and modified cells between two ticks.
    TimelineDiff diff(int64_t fromTick, int64_t toTick);

    /// Serializes/deserializes the entire timeline (keyframes + sparse deltas).
    bool saveToFile(const std::string& path, std::string* outError = nullptr) const;
    static std::shared_ptr<TableTimeline> loadFromFile(const std::string& path,
                                                     std::string* outError = nullptr);

private:
    TableTimeline() = default;

    void enforceWindowLimit();
    ptrdiff_t resolveTickIndex(int64_t tick) const;
    void ensureScrubAt(size_t targetIdx);

    std::shared_ptr<Table> liveTable_;
    TimelineOptions opts_;
    std::deque<TickDelta> entries_;
    TickDelta staged_;
    std::shared_ptr<const TableSnapshot> lastCommittedSnap_;

    // Scrub cursor cache for O(1) incremental playback without mutating liveTable_.
    std::shared_ptr<Table> scrubTable_;
    std::shared_ptr<const TableSnapshot> scrubSnap_;
    size_t scrubIdx_ = SIZE_MAX;
};

}  // namespace brotable
