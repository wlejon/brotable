#include "brotable/table_timeline.h"

#include <array>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <iostream>

using namespace brotable;

int main() {
    auto tbl = std::make_shared<Table>(std::vector<ColumnDef>{
        {"id", ColType::I64},
        {"pc", ColType::I64},
        {"heap_bytes", ColType::F64},
        {"state", ColType::String},
    });

    TimelineOptions opts;
    opts.keyframeInterval = 4;
    TableTimeline tl(tbl, opts);

    std::vector<RowLoc> locs;
    for (int i = 0; i < 10; ++i) {
        if (i < 5) {
            std::array<ScalarValue, 4> rowVals{
                ScalarValue::makeI64(i + 1),
                ScalarValue::makeI64(100 + i * 4),
                ScalarValue::makeF64(64.0 * (i + 1)),
                ScalarValue::makeString("running"),
            };
            auto loc = tl.appendRow(rowVals);
            locs.push_back(loc);
        } else {
            const size_t idx = (i == 9) ? 0 : static_cast<size_t>(i - 5);
            assert(tl.updateCell(locs[idx], 1, ScalarValue::makeI64(500 + i * 10)));
            assert(tl.updateCell(locs[idx], 2, ScalarValue::makeF64(1000.0 + i)));
            if (i == 8) assert(tl.removeRow(locs[4]));
        }
        assert(tl.commit(10 + i * 10, "tick_" + std::to_string(i)));
    }

    // Bulk commitSnapshot after typed batch insert
    std::vector<int64_t> ids{100, 101};
    std::vector<int64_t> pcs{900, 904};
    std::vector<double> hb{256.0, 512.0};
    const void* colPtrs[4] = {ids.data(), pcs.data(), hb.data(), nullptr};
    tbl->appendTypedBatch(2, colPtrs);
    assert(tl.commitSnapshot(200, "bulk"));
    assert(tl.tickCount() == 11);
    assert(tl.minTick() == 10);
    assert(tl.maxTick() == 200);

    // Scrub backward and forward
    auto s1 = tl.snapshotAt(10);
    assert(s1 && s1->rowCount() == 1);
    auto s5 = tl.snapshotAt(50);
    assert(s5 && s5->rowCount() == 5);
    assert(s5->getCell(1, 0, 0).i64 == 100);

    auto s8 = tl.snapshotAt(80);
    assert(s8 && s8->rowCount() == 5);
    assert(s8->getCell(1, 0, 0).i64 == 550);

    auto s9 = tl.snapshotAt(90);
    assert(s9 && s9->rowCount() == 4);  // row 4 removed at i=8 (tick 90)

    auto s200 = tl.snapshotAt(200);
    assert(s200 && s200->rowCount() == 6);

    // Materialize mutable table at past tick
    auto mat = tl.materializeAt(60);
    assert(mat && mat->rowCount() == 5);
    assert(mat->getCell(locs[0], 1).i64 == 550);
    assert(mat->getCell(locs[1], 1).i64 == 104);  // updated at i=6 (tick 70), not yet at 60

    // Diff across ticks
    auto d = tl.diff(50, 90);
    assert(d.added.empty());
    assert(d.removed.size() == 1);
    assert(d.removed[0].loc.rowIdx == locs[4].rowIdx);
    assert(!d.modified.empty());

    // Persistence round-trip
    std::string path = (std::filesystem::temp_directory_path() / "brotable_test_tl.brtl").string();
    std::string err;
    assert(tl.saveToFile(path, &err));
    auto loaded = TableTimeline::loadFromFile(path, &err);
    assert(loaded && loaded->tickCount() == tl.tickCount());
    auto loadedS9 = loaded->snapshotAt(90);
    auto loadedS200 = loaded->snapshotAt(200);
    assert(loadedS9 && loadedS9->rowCount() == 4);
    assert(loadedS200 && loadedS200->rowCount() == 6);
    std::remove(path.c_str());

    // Ring-buffered maxTicks
    auto ringTbl = std::make_shared<Table>(std::vector<ColumnDef>{{"v", ColType::I64}});
    TimelineOptions ringOpts;
    ringOpts.keyframeInterval = 3;
    ringOpts.maxTicks = 4;
    TableTimeline ring(ringTbl, ringOpts);
    for (int t = 1; t <= 8; ++t) {
        std::array<ScalarValue, 1> rv{ScalarValue::makeI64(t)};
        ring.appendRow(rv);
        assert(ring.commit(t));
    }
    assert(ring.tickCount() == 4);
    assert(ring.minTick() == 5);
    auto r5 = ring.snapshotAt(5);
    auto r8 = ring.snapshotAt(8);
    assert(r5 && r5->rowCount() == 5);
    assert(r8 && r8->rowCount() == 8);

    std::cout << "test_timeline passed\n";
    return 0;
}
