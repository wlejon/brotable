#include "brotable/table_arrow_ipc.h"
#include "brotable/table_reactive.h"
#include "brotable/table_timeline.h"

#include <array>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace brotable;

int main() {
    // 1. U64 column + Dict + Nullable String + Bool + F64
    Table tbl({
        {"addr", ColType::U64},
        {"kind", ColType::Dict},
        {"bytes", ColType::F64},
        {"pinned", ColType::Bool},
        {"label", ColType::String},
    });
    assert(tbl.createIndex("addr"));
    assert(tbl.createRangeIndex("addr"));

    for (uint64_t i = 0; i < 4200; ++i) {
        const uint64_t addr = 0xFFFF000000000000ULL + (i * 64ULL);
        std::array<ScalarValue, 5> row{
            ScalarValue::makeU64(addr),
            ScalarValue::makeDict(0, (i & 1) ? "closure" : "tensor"),
            ScalarValue::makeF64(static_cast<double>(64 + (i % 10) * 16)),
            ScalarValue::makeBool((i % 3) == 0),
            (i % 7 == 0) ? ScalarValue::makeNull() : ScalarValue::makeString("obj_" + std::to_string(i)),
        };
        tbl.appendRow(row);
    }

    // U64 hash & range query lookup (high-bit addresses > INT64_MAX)
    {
        QueryPlan p;
        const uint64_t targetAddr = 0xFFFF000000000000ULL + (100ULL * 64ULL);
        p.filters.push_back(p.exprs.bin(ExprOp::Eq, p.exprs.col("addr"),
                                        p.exprs.lit(ScalarValue::makeU64(targetAddr))));
        auto r = executeQuery(*tbl.snapshot(), p);
        assert(r.ok && r.table && r.table->rowCount() == 1);
        assert(r.table->getCell({0, 0}, 0).u64 == targetAddr);

        QueryPlan rp;
        const uint64_t cutAddr = 0xFFFF000000000000ULL + (4195ULL * 64ULL);
        rp.filters.push_back(rp.exprs.bin(ExprOp::Ge, rp.exprs.col("addr"),
                                          rp.exprs.lit(ScalarValue::makeU64(cutAddr))));
        auto rr = executeQuery(*tbl.snapshot(), rp);
        assert(rr.ok && rr.table && rr.table->rowCount() == 5);
    }

    auto snap = tbl.snapshot();

    // 2. Arrow IPC Stream serialize -> deserialize round-trip
    std::vector<uint8_t> ipcBytes;
    std::string err;
    assert(serializeArrowIpcStream(*snap, ipcBytes, &err));
    assert(ipcBytes.size() > 64);

    std::shared_ptr<Table> streamTbl;
    assert(deserializeArrowIpcStream(ipcBytes.data(), ipcBytes.size(), streamTbl, &err));
    assert(streamTbl && streamTbl->rowCount() == 4200);
    assert(streamTbl->getCell({0, 5}, 0).u64 == 0xFFFF000000000000ULL + 5ULL * 64ULL);
    assert(streamTbl->getCell({0, 5}, 1).str == "closure");
    assert(streamTbl->getCell({0, 7}, 4).isNull);
    assert(streamTbl->getCell({1, 0}, 0).u64 == 0xFFFF000000000000ULL + 4096ULL * 64ULL);

    // 3. Arrow IPC File ("ARROW1") save -> wire-format framing audit -> load -> zero-copy mmap
    std::string path = (std::filesystem::temp_directory_path() / "brotable_test.arrow").string();
    assert(saveArrowIpcFile(*snap, path, &err));

    // Wire-format audit: ARROW1\0\0 header, 0xFFFFFFFF continuation at offset 8, footer len + ARROW1 tail
    {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        assert(f.good());
        const size_t sz = static_cast<size_t>(f.tellg());
        assert(sz > 32);
        std::vector<uint8_t> raw(sz);
        f.seekg(0);
        f.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(sz));
        assert(std::memcmp(raw.data(), "ARROW1\0\0", 8) == 0);
        uint32_t cont0 = 0;
        std::memcpy(&cont0, raw.data() + 8, 4);
        assert(cont0 == 0xFFFFFFFFu);
        assert(std::memcmp(raw.data() + sz - 6, "ARROW1", 6) == 0);
        int32_t footerLen = 0;
        std::memcpy(&footerLen, raw.data() + sz - 10, 4);
        assert(footerLen > 0 && static_cast<size_t>(footerLen) + 18 < sz);

        // Corrupt / truncated IPC stream must fail cleanly without crashing
        std::shared_ptr<Table> badTbl;
        std::string badErr;
        assert(!deserializeArrowIpcStream(raw.data(), 12, badTbl, &badErr));
        assert(!badErr.empty());
        std::vector<uint8_t> junk(64, 0xAB);
        assert(!deserializeArrowIpcStream(junk.data(), junk.size(), badTbl, &badErr));
    }

    auto loaded = loadArrowIpcFile(path, &err);
    assert(loaded && loaded->rowCount() == 4200);

    auto mmapped = mmapArrowIpcFile(path, &err);
    assert(mmapped && mmapped->rowCount() == 4200);
    assert(mmapped->chunks.size() == 2);
    // Numeric & Dict columns in mapped chunks point zero-copy directly into mmap file pages!
    assert(mmapped->chunks[0].columns[0]->isMapped());
    assert(mmapped->chunks[0].columns[1]->isMapped());
    assert(mmapped->chunks[0].columns[2]->isMapped());
    assert(mmapped->getCell(0, 1, 100).u64 == 0xFFFF000000000000ULL + 4196ULL * 64ULL);
    mmapped.reset();
    std::remove(path.c_str());

    // 4. Snapshot-driven ReactiveQuery scrubbing across TableTimeline ticks
    auto live = std::make_shared<Table>(std::vector<ColumnDef>{
        {"id", ColType::I64}, {"kind", ColType::Dict}, {"bytes", ColType::F64}
    });
    TableTimeline tl(live, TimelineOptions{2, 0});
    for (int i = 0; i < 6; ++i) {
        std::array<ScalarValue, 3> r{
            ScalarValue::makeI64(i),
            ScalarValue::makeDict(0, (i & 1) ? "closure" : "tensor"),
            ScalarValue::makeF64(100.0 * (i + 1)),
        };
        tl.appendRow(r);
        assert(tl.commit(i + 1));
    }

    QueryPlan aggPlan;
    aggPlan.groupKeys.push_back(aggPlan.exprs.col("kind"));
    aggPlan.groupAliases.push_back("kind");
    aggPlan.aggregates.push_back(AggSpec{
        AggSpec::Kind::Sum, "total_bytes", aggPlan.exprs.col("bytes"), ColType::F64});
    ReactiveQuery detachedRq(std::move(aggPlan));

    auto r3 = detachedRq.refreshFromSnapshot(tl.snapshotAt(3));
    assert(r3.changed && r3.table && r3.table->rowCount() == 2);
    auto r3Again = detachedRq.refreshFromSnapshot(tl.snapshotAt(3));
    assert(!r3Again.changed);
    auto r6 = detachedRq.refreshFromSnapshot(tl.snapshotAt(6));
    assert(r6.changed && r6.table && r6.table->rowCount() == 2);

    std::cout << "test_arrow_ipc passed\n";
    return 0;
}
