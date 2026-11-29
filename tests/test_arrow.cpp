#include "brotable/table_arrow.h"

#include <array>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>

using namespace brotable;

int main() {
    Table tbl({
        {"i32", ColType::I32},
        {"i64", ColType::I64},
        {"f64", ColType::F64},
        {"flag", ColType::Bool},
        {"tag", ColType::Dict},
        {"msg", ColType::String},
    });

    // 5000 rows spanning 2 chunks, including nulls & tombstones
    for (int i = 0; i < 5000; ++i) {
        auto idVal = ScalarValue::makeI32(i);
        auto bigVal = (i % 7 == 0) ? ScalarValue::makeNull() : ScalarValue::makeI64(1000LL + i);
        auto dblVal = ScalarValue::makeF64(i * 0.25);
        auto boolVal = ScalarValue::makeBool((i & 1) == 0);
        auto dictVal = ScalarValue::makeDict(0, (i % 3 == 0) ? "alpha" : "beta");
        auto strVal = (i % 11 == 0) ? ScalarValue::makeNull()
                                    : ScalarValue::makeString("row_" + std::to_string(i));
        std::array<ScalarValue, 6> row{idVal, bigVal, dblVal, boolVal, dictVal, strVal};
        tbl.appendRow(row);
    }
    // Create a tombstone in chunk 0 to verify compaction during Arrow export
    assert(tbl.removeRow({0, 5}));

    auto snap = tbl.snapshot();

    // 1. Single chunk export + zero-copy pointer check on contiguous chunk 1
    ArrowSchema aSchema{};
    ArrowArray aArray{};
    std::string err;
    assert(exportChunkToArrow(*snap, 1, &aSchema, &aArray, &err));
    assert(aArray.length == 5000 - 4096);
    assert(aSchema.n_children == 6);
    // Chunk 1 has no tombstones and i32 has no nulls -> true zero-copy buffer pointer!
    assert(aArray.children[0]->buffers[1] == snap->chunks[1].columns[0]->rawData());

    Table importedChunk1(snap->schema.columns);
    assert(importFromArrow(importedChunk1, &aSchema, &aArray, &err));
    assert(importedChunk1.rowCount() == static_cast<size_t>(aArray.length));
    assert(importedChunk1.getCell({0, 0}, 0).i64 == 4096);
    assert(importedChunk1.getCell({0, 0}, 3).i64 == 1);
    assert(importedChunk1.getCell({0, 0}, 4).str == "beta");

    aSchema.release(&aSchema);
    aArray.release(&aArray);

    // 2. Full snapshot stream export -> fresh Table round-trip
    ArrowArrayStream stream{};
    assert(exportSnapshotToArrowStream(snap, &stream, &err));
    auto roundTrip = tableFromArrowStream(&stream, &err);
    assert(roundTrip && err.empty());
    assert(roundTrip->rowCount() == 4999);  // 5000 - 1 tombstone

    // Verify row 5 (originally row 6 after tombstone compaction in chunk 0)
    assert(roundTrip->getCell({0, 5}, 0).i64 == 6);
    assert(!roundTrip->getCell({0, 5}, 1).isNull);
    assert(roundTrip->getCell({0, 5}, 1).i64 == 1006);
    // Row 6 (originally 7): i64 should be NULL!
    assert(roundTrip->getCell({0, 6}, 0).i64 == 7);
    assert(roundTrip->getCell({0, 6}, 1).isNull);
    // Dict & String round-trip on row 10 in chunk 1
    RowLoc loc{};
    assert(roundTrip->resolveAliveRow(4998, loc));
    assert(roundTrip->getCell(loc, 0).i64 == 4999);
    assert(roundTrip->getCell(loc, 5).str == "row_4999");

    // 3. Numeric-only stream zero-copy ownership test (all chunks <= 4096, 0 nulls)
    Table numTbl({{"a", ColType::I32}, {"b", ColType::F64}, {"addr", ColType::U64}});
    for (int i = 0; i < 100; ++i) {
        std::array<ScalarValue, 3> r{
            ScalarValue::makeI32(i),
            ScalarValue::makeF64(i * 1.5),
            ScalarValue::makeU64(0xCAFE000000000000ULL + static_cast<uint64_t>(i)),
        };
        numTbl.appendRow(r);
    }
    auto numSnap = numTbl.snapshot();
    ArrowArrayStream numStream{};
    assert(exportSnapshotToArrowStream(numSnap, &numStream, &err));
    auto zcRoundTrip = tableFromArrowStream(&numStream, &err);
    assert(zcRoundTrip && zcRoundTrip->rowCount() == 100);
    // Verify imported ColumnChunk directly shares mapped numeric pointer from ArrowArray!
    auto zcSnap = zcRoundTrip->snapshot();
    assert(zcSnap->chunks[0].columns[0]->isMapped());
    assert(zcSnap->chunks[0].columns[2]->isMapped());
    assert(zcSnap->chunks[0].columns[0]->rawData() == numSnap->chunks[0].columns[0]->rawData());
    assert(zcSnap->getCell(2, 0, 7).u64 == 0xCAFE000000000007ULL);

    std::cout << "test_arrow passed\n";
    return 0;
}
