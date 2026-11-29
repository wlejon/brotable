#include "brotable/table_stream.h"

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

    std::cout << "test_stream passed\n";
    return 0;
}
