#pragma once

#include "brotable/query_ir.h"
#include "brotable/table.h"

#include <memory>
#include <span>
#include <string>
#include <vector>

namespace brotable {

/// Evaluates analytic/sliding window specifications over `snap` and returns a new
/// Table containing all columns of `snap` followed by one column per window spec.
/// Input row order is preserved while partitioning and sorting via index permutations.
std::shared_ptr<Table> evaluateWindows(const TableSnapshot& snap,
                                       std::span<const WindowSpec> windows,
                                       std::string* outError = nullptr);

struct DerivedColumnSpec {
    std::string name;
    ColType outputType = ColType::F64;
    ExprArena exprs;
    uint32_t rootExpr = kInvalidExpr;
};

/// Materializes derived virtual columns alongside all existing columns of `snap`,
/// executing via Brass SIMD JIT when expressions are jittable.
std::shared_ptr<Table> materializeDerivedColumns(const TableSnapshot& snap,
                                                 std::span<const DerivedColumnSpec> specs,
                                                 bool useJit = true,
                                                 std::string* outError = nullptr);

namespace detail {
std::shared_ptr<Table> applyWindowStageAndTail(const TableSnapshot& preWindowSnap,
                                               std::vector<WindowSpec> windows,
                                               ExprArena exprs,
                                               std::vector<OrderByItem> orderBy,
                                               int64_t limit,
                                               int64_t offset,
                                               bool useJit,
                                               bool useParallel,
                                               std::string* outError);
}  // namespace detail

}  // namespace brotable
