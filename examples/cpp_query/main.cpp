#include "brotable/brotable.h"

#include <iostream>
#include <memory>

int main() {
    auto tbl = std::make_shared<brotable::Table>(std::vector<brotable::ColumnDef>{
        {"id", brotable::ColType::I64},
        {"x", brotable::ColType::F64},
        {"y", brotable::ColType::F64},
        {"energy", brotable::ColType::F64},
    });
    tbl->createSpatialIndex("xy", {1, 2}, 10.0);

    for (int i = 0; i < 8; ++i) {
        brotable::ScalarValue row[] = {
            brotable::ScalarValue::makeI64(i),
            brotable::ScalarValue::makeF64(i * 4.0),
            brotable::ScalarValue::makeF64(i * 3.0),
            brotable::ScalarValue::makeF64(i * i * 1.5),
        };
        tbl->appendRow(row);
    }

    brotable::QueryPlan plan;
    auto energy = plan.exprs.col("energy");
    plan.filters.push_back(plan.exprs.bin(brotable::ExprOp::Gt, energy,
                                          plan.exprs.lit(brotable::ScalarValue::makeF64(10.0))));
    plan.selectItems.push_back({"id", plan.exprs.col("id"), brotable::ColType::I64});
    plan.selectItems.push_back({"energy", energy, brotable::ColType::F64});

    auto snap = tbl->snapshot();
    auto res = brotable::executeQuery(*snap, plan);
    std::cout << "brotable " << brotable::version()
              << " | matched=" << (res.table ? res.table->rowCount() : 0)
              << " | usedJit=" << res.usedJit
              << " usedSimd=" << res.usedSimd << "\n";
    return res.ok ? 0 : 1;
}
