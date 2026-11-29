#include "brotable/query_exec.h"
#include "brotable/query_window.h"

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
        {"part", ColType::String},
        {"tick", ColType::I64},
        {"val", ColType::F64},
    });
    auto addRow = [&](const char* p, int64_t t, double v) {
        std::array<ScalarValue, 3> row{
            ScalarValue::makeString(p),
            ScalarValue::makeI64(t),
            ScalarValue::makeF64(v),
        };
        tbl.appendRow(row);
    };
    // Insert intentionally unsorted across partitions to test permutation ordering + input preservation
    addRow("A", 2, 20.0);
    addRow("B", 1, 100.0);
    addRow("A", 1, 10.0);
    addRow("A", 3, 50.0);
    addRow("B", 2, 130.0);
    addRow("A", 3, 70.0);

    auto snap = tbl.snapshot();

    std::vector<WindowSpec> specs;
    {
        WindowSpec s;
        s.op = WindowOp::RowNumber;
        s.alias = "rn";
        s.partitionBy = {"part"};
        s.orderBy = {{"tick", false}, {"val", false}};
        specs.push_back(s);
    }
    {
        WindowSpec s;
        s.op = WindowOp::Rank;
        s.alias = "rk";
        s.partitionBy = {"part"};
        s.orderBy = {{"tick", false}};
        specs.push_back(s);
    }
    {
        WindowSpec s;
        s.op = WindowOp::DenseRank;
        s.alias = "drk";
        s.partitionBy = {"part"};
        s.orderBy = {{"tick", false}};
        specs.push_back(s);
    }
    {
        WindowSpec s;
        s.op = WindowOp::Delta;
        s.alias = "dv";
        s.inputCol = "val";
        s.partitionBy = {"part"};
        s.orderBy = {{"tick", false}, {"val", false}};
        s.offset = 1;
        specs.push_back(s);
    }
    {
        WindowSpec s;
        s.op = WindowOp::RollingAvg;
        s.alias = "ravg";
        s.inputCol = "val";
        s.partitionBy = {"part"};
        s.orderBy = {{"tick", false}, {"val", false}};
        s.framePreceding = 1;
        s.frameFollowing = 0;
        specs.push_back(s);
    }

    std::string err;
    auto out = evaluateWindows(*snap, specs, &err);
    assert(out && err.empty());
    assert(out->rowCount() == 6);
    assert(out->columnCount() == 8);

    // Row 0 is (A, tick=2, val=20): second in A -> rn=2, rk=2, drk=2, dv=10, ravg=(10+20)/2=15
    RowLoc r0{0, 0};
    assert(out->getCell(r0, 3).i64 == 2);
    assert(out->getCell(r0, 4).i64 == 2);
    assert(std::abs(out->getCell(r0, 6).f64 - 10.0) < 1e-6);
    assert(std::abs(out->getCell(r0, 7).f64 - 15.0) < 1e-6);

    // Row 5 is (A, tick=3, val=70): tied on tick=3 -> rk=3 (same as row 3!), drk=3, rn=4
    RowLoc r5{0, 5};
    assert(out->getCell(r5, 3).i64 == 4);
    assert(out->getCell(r5, 4).i64 == 3);
    assert(out->getCell(r5, 5).i64 == 3);

    // Embedded inside QueryPlan::windows + ORDER BY
    QueryPlan plan;
    auto partCol = plan.exprs.col("part");
    auto litA = plan.exprs.lit(ScalarValue::makeString("A"));
    plan.filters.push_back(plan.exprs.bin(ExprOp::StrEq, partCol, litA));
    WindowSpec cum;
    cum.op = WindowOp::CumSum;
    cum.alias = "cum_val";
    cum.inputCol = "val";
    cum.orderBy = {{"tick", false}, {"val", false}};
    plan.windows.push_back(cum);
    plan.orderBy.push_back({plan.exprs.col("cum_val"), true});
    plan.limit = 2;

    auto qres = executeQuery(*snap, plan);
    assert(qres.ok && qres.table);
    assert(qres.table->rowCount() == 2);
    assert(std::abs(qres.table->getCell({0, 0}, 3).f64 - 150.0) < 1e-6);  // 10+20+50+70

    // MaterializeDerivedColumns via Brass SIMD JIT
    DerivedColumnSpec dspec;
    dspec.name = "scaled";
    dspec.outputType = ColType::F64;
    auto vExpr = dspec.exprs.col("val");
    auto c2 = dspec.exprs.lit(ScalarValue::makeF64(2.0));
    auto c5 = dspec.exprs.lit(ScalarValue::makeF64(5.0));
    dspec.rootExpr = dspec.exprs.bin(ExprOp::Add, dspec.exprs.bin(ExprOp::Mul, vExpr, c2), c5);

    std::vector<DerivedColumnSpec> dspecs;
    dspecs.push_back(std::move(dspec));
    auto derivedTbl = materializeDerivedColumns(*snap, dspecs, true, &err);
    assert(derivedTbl && derivedTbl->rowCount() == 6);
    assert(std::abs(derivedTbl->getCell({0, 0}, 3).f64 - 45.0) < 1e-6);  // 20*2+5

    std::cout << "test_window passed\n";
    return 0;
}
