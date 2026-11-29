#include "brotable/table_stream.h"
#include "brotable/table_reactive.h"

#include <array>
#include <atomic>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
#include <thread>

using namespace brotable;

int main() {
    Schema schema;
    schema.addColumn("id", ColType::I32);
    schema.addColumn("x", ColType::F32);
    schema.addColumn("y", ColType::F32);
    schema.addColumn("flag", ColType::Bool);
    Table tbl(schema.columns);

    // 1. Multi-threaded StreamIngestor with ring-buffer maxChunks = 2
    StreamOptions sopts;
    sopts.maxChunks = 2;
    sopts.maxPendingChunks = 32;
    StreamIngestor ingestor(schema, sopts);

    std::thread producer([&]() {
        // Push 3 full chunks worth + remainder = 12300 rows -> 4 chunks total (3rd evicted on drain)
        std::vector<int32_t> ids(4096);
        std::vector<float> xs(4096), ys(4096);
        std::vector<uint8_t> fl(4096, 1);
        for (int b = 0; b < 3; ++b) {
            for (uint32_t i = 0; i < 4096; ++i) {
                ids[i] = b * 4096 + static_cast<int32_t>(i);
                xs[i] = static_cast<float>(i);
                ys[i] = static_cast<float>(i) * 0.5f;
            }
            const void* ptrs[4] = {ids.data(), xs.data(), ys.data(), fl.data()};
            assert(ingestor.pushTypedBatch(4096, ptrs) == 4096);
        }
        std::array<ScalarValue, 4> extra{
            ScalarValue::makeI32(99999),
            ScalarValue::makeF32(10.0f),
            ScalarValue::makeF32(20.0f),
            ScalarValue::makeBool(false),
        };
        assert(ingestor.pushRow(extra));
        ingestor.flush();
    });
    producer.join();

    auto snap = ingestor.drainAndSnapshot(tbl);
    assert(snap);
    assert(tbl.chunkCount() == 2);  // capped by maxChunks = 2!
    assert(tbl.rowCount() == 4096 + 1);
    auto st = ingestor.stats();
    assert(st.rowsPushed == 3 * 4096 + 1);
    assert(st.chunksEvicted == 2);

    // 2. Zero-copy chunk lifetime test
    std::atomic<int> freed{0};
    {
        auto* rawX = new float[4]{1.0f, 2.0f, 3.0f, 4.0f};
        auto* rawY = new float[4]{10.0f, 20.0f, 30.0f, 40.0f};
        auto* rawId = new int32_t[4]{100, 101, 102, 103};
        auto* rawFl = new uint8_t[4]{1, 0, 1, 0};
        std::shared_ptr<void> owner(rawX, [&](void*) {
            delete[] rawX;
            delete[] rawY;
            delete[] rawId;
            delete[] rawFl;
            freed.store(1);
        });

        Table zcTbl(schema.columns);
        Table::ZeroCopyColumnRef refs[4]{
            {reinterpret_cast<const uint8_t*>(rawId), 4 * sizeof(int32_t), nullptr, 0, nullptr, owner},
            {reinterpret_cast<const uint8_t*>(rawX), 4 * sizeof(float), nullptr, 0, nullptr, owner},
            {reinterpret_cast<const uint8_t*>(rawY), 4 * sizeof(float), nullptr, 0, nullptr, owner},
            {rawFl, 4 * sizeof(uint8_t), nullptr, 0, nullptr, owner},
        };
        std::string err;
        assert(zcTbl.appendZeroCopyChunk(4, refs, &err));
        auto zsnap = zcTbl.snapshot();
        assert(zsnap->chunks[0].columns[1]->rawData() == reinterpret_cast<const uint8_t*>(rawX));

        // Pack AoS GPU buffer with scale & bias
        PackSpec aos;
        aos.layout = PackLayout::AoS;
        aos.aosStrideBytes = 16;  // float x, float y, int32 id, float pad
        aos.fields = {
            {"x", -1, PackDtype::F32, 2.0, 1.0, 0},
            {"y", -1, PackDtype::F32, 1.0, 0.0, 4},
            {"id", -1, PackDtype::I32, 1.0, 0.0, 8},
        };
        std::vector<uint8_t> gpuBuf(computePackedBytes(aos, 4));
        assert(gpuBuf.size() == 64);
        auto pr = packSnapshotInto(*zsnap, aos, gpuBuf.data(), gpuBuf.size());
        assert(pr.ok && pr.rowsPacked == 4);
        float x0 = 0.0f, y3 = 0.0f;
        int32_t id2 = 0;
        std::memcpy(&x0, gpuBuf.data() + 0, 4);
        std::memcpy(&id2, gpuBuf.data() + 2 * 16 + 8, 4);
        std::memcpy(&y3, gpuBuf.data() + 3 * 16 + 4, 4);
        assert(std::abs(x0 - 3.0f) < 1e-6f);   // 1*2 + 1
        assert(id2 == 102);
        assert(std::abs(y3 - 40.0f) < 1e-6f);

        // SoA packing
        PackSpec soa;
        soa.layout = PackLayout::SoA;
        soa.fields = {{"x", -1, PackDtype::F32}, {"y", -1, PackDtype::F32}};
        std::vector<float> soaBuf(8);
        auto prSoa = packSnapshotInto(*zsnap, soa, soaBuf.data(), soaBuf.size() * sizeof(float));
        assert(prSoa.ok && std::abs(soaBuf[3] - 4.0f) < 1e-6f && std::abs(soaBuf[4] - 10.0f) < 1e-6f);

        // Incremental dirty chunk packing
        Table mutTbl(schema.columns);
        for (int i = 0; i < 4100; ++i) {
            std::array<ScalarValue, 4> r{
                ScalarValue::makeI32(i),
                ScalarValue::makeF32(static_cast<float>(i)),
                ScalarValue::makeF32(0.0f),
                ScalarValue::makeBool(true),
            };
            mutTbl.appendRow(r);
        }
        auto sBefore = mutTbl.snapshot();
        PackSpec dirtySpec{PackLayout::AoS, {{"x", -1, PackDtype::F32}}, 4};
        std::vector<float> dst(4100, -1.0f);
        auto pAll = packSnapshotInto(*sBefore, dirtySpec, dst.data(), dst.size() * sizeof(float));
        assert(pAll.ok && pAll.rowsPacked == 4100);

        mutTbl.updateCell({1, 0}, 1, ScalarValue::makeF32(777.0f));
        auto sAfter = mutTbl.snapshot();
        auto pDirty = packDirtyChunksInto(*sAfter, sBefore->version, dirtySpec,
                                          dst.data(), dst.size() * sizeof(float));
        assert(pDirty.ok && pDirty.chunksTouched == 1 && pDirty.rowsPacked == 4);
        assert(std::abs(dst[4096] - 777.0f) < 1e-6f);

        owner.reset();
        assert(freed.load() == 0);  // still held by zcTbl and zsnap!
    }
    assert(freed.load() == 1);  // released when table & snapshot drop

    // 4. Sliding ring buffer ReactiveQuery reuse across append + evictOldestChunks + packChunkInto
    {
        auto ringTbl = std::make_shared<Table>(std::vector<ColumnDef>{
            {"ch", ColType::I32}, {"val", ColType::F32},
        });
        StreamOptions ringOpts;
        ringOpts.maxChunks = 8;
        ringOpts.maxPendingChunks = 16;
        StreamIngestor ringStream(ringTbl->schema(), ringOpts);

        QueryPlan aggPlan;
        aggPlan.groupKeys.push_back(aggPlan.exprs.col("ch"));
        aggPlan.groupAliases.push_back("ch");
        aggPlan.aggregates.push_back(AggSpec{AggSpec::Kind::Count, "cnt", kInvalidExpr, ColType::I64});
        aggPlan.aggregates.push_back(AggSpec{AggSpec::Kind::Sum, "total", aggPlan.exprs.col("val"), ColType::F64});
        ReactiveQuery aggRq(ringTbl, std::move(aggPlan));

        QueryPlan fltPlan;
        fltPlan.filters.push_back(fltPlan.exprs.bin(
            ExprOp::Gt, fltPlan.exprs.col("val"), fltPlan.exprs.lit(ScalarValue::makeF64(5.0))));
        ReactiveQuery fltRq(ringTbl, std::move(fltPlan));

        std::vector<int32_t> chBuf(kChunkRows);
        std::vector<float> valBuf(kChunkRows);
        auto pushChunk = [&](float baseVal) {
            for (uint32_t i = 0; i < kChunkRows; ++i) {
                chBuf[i] = static_cast<int32_t>(i & 7);
                valBuf[i] = baseVal;
            }
            const void* ptrs[2] = {chBuf.data(), valBuf.data()};
            ringStream.pushTypedBatch(kChunkRows, ptrs);
            ringStream.drain(*ringTbl);
        };

        for (int c = 0; c < 8; ++c) pushChunk(static_cast<float>(c + 1));
        assert(ringTbl->chunkCount() == 8);
        auto r0 = aggRq.refresh();
        auto f0 = fltRq.refresh();
        assert(r0.recomputedChunks == 8 && r0.reusedChunks == 0);
        assert(f0.recomputedChunks == 8 && f0.reusedChunks == 0);

        // Push 9th chunk -> evicts chunk 0, appends chunk 8 -> 7 untouched chunks reused!
        pushChunk(10.0f);
        assert(ringTbl->chunkCount() == 8);
        assert(ringStream.stats().chunksEvicted == 1);
        auto r1 = aggRq.refresh();
        auto f1 = fltRq.refresh();
        assert(r1.reusedChunks == 7 && r1.recomputedChunks == 1);
        assert(f1.reusedChunks == 7 && f1.recomputedChunks == 1);
        // Check group 0 count = 8 * (4096/8) = 4096 and sum = (2+3+4+5+6+7+8+10) * 512 = 45 * 512 = 23040
        double sumCh0 = 0.0;
        for (size_t i = 0; i < r1.table->rowCount(); ++i) {
            if (r1.table->getCell({0, static_cast<uint32_t>(i)}, 0).i64 == 0) {
                sumCh0 = r1.table->getCell({0, static_cast<uint32_t>(i)}, 2).f64;
            }
        }
        assert(std::abs(sumCh0 - 23040.0) < 1e-3);

        // Single-chunk packChunkInto into fixed ring slot
        PackSpec oneSpec{PackLayout::AoS, {{"val", -1, PackDtype::F32}}, 4};
        std::vector<float> slotBuf(kChunkRows, 0.0f);
        auto snapRing = ringTbl->snapshot();
        auto pk = packChunkInto(*snapRing, 7, oneSpec, slotBuf.data(), slotBuf.size() * sizeof(float));
        assert(pk.ok && pk.rowsPacked == kChunkRows && pk.chunksTouched == 1);
        assert(std::abs(slotBuf[0] - 10.0f) < 1e-5f);

        // Cross-table refreshFromSnapshot must never collide on chunkId
        auto tblA = std::make_shared<Table>(ringTbl->schema().columns);
        auto tblB = std::make_shared<Table>(ringTbl->schema().columns);
        std::array<ScalarValue, 2> rowA{ScalarValue::makeI32(0), ScalarValue::makeF32(100.0f)};
        std::array<ScalarValue, 2> rowB{ScalarValue::makeI32(0), ScalarValue::makeF32(250.0f)};
        tblA->appendRow(rowA);
        tblB->appendRow(rowB);
        tblB->appendRow(rowB);
        QueryPlan detPlan;
        detPlan.groupKeys.push_back(detPlan.exprs.col("ch"));
        detPlan.groupAliases.push_back("ch");
        detPlan.aggregates.push_back(AggSpec{AggSpec::Kind::Sum, "s", detPlan.exprs.col("val"), ColType::F64});
        ReactiveQuery detRq(std::move(detPlan));
        auto ra = detRq.refreshFromSnapshot(tblA->snapshot());
        auto rb = detRq.refreshFromSnapshot(tblB->snapshot());
        assert(ra.recomputedChunks == 1 && ra.reusedChunks == 0);
        assert(rb.recomputedChunks == 1 && rb.reusedChunks == 0);
        assert(std::abs(rb.table->getCell({0, 0}, 1).f64 - 500.0) < 1e-3);
    }

    std::cout << "test_stream passed\n";
    return 0;
}
