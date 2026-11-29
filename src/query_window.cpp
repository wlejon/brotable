#include "brotable/query_window.h"

#include "brotable/query_eval.h"
#include "brotable/query_exec.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace brotable {

namespace {

int cmpScalar(const ScalarValue& a, const ScalarValue& b) {
    if (a.isNull && b.isNull) return 0;
    if (a.isNull) return 1;
    if (b.isNull) return -1;
    if (a.type == ColType::String || b.type == ColType::String) {
        if (a.str < b.str) return -1;
        if (a.str > b.str) return 1;
        return 0;
    }
    if (colTypeIsFloat(a.type) || colTypeIsFloat(b.type)) {
        double da = colTypeIsFloat(a.type) ? a.f64
                                           : (colTypeIsUnsignedInt(a.type) ? static_cast<double>(a.u64)
                                                                           : static_cast<double>(a.i64));
        double db = colTypeIsFloat(b.type) ? b.f64
                                           : (colTypeIsUnsignedInt(b.type) ? static_cast<double>(b.u64)
                                                                           : static_cast<double>(b.i64));
        if (da < db) return -1;
        if (da > db) return 1;
        return 0;
    }
    if ((a.type == ColType::U64 || a.type == ColType::U32) &&
        (b.type == ColType::U64 || b.type == ColType::U32)) {
        if (a.u64 < b.u64) return -1;
        if (a.u64 > b.u64) return 1;
        return 0;
    }
    if (a.i64 < b.i64) return -1;
    if (a.i64 > b.i64) return 1;
    return 0;
}

double asDouble(const ScalarValue& v) {
    if (v.isNull) return 0.0;
    if (colTypeIsFloat(v.type)) return v.f64;
    if (colTypeIsUnsignedInt(v.type)) return static_cast<double>(v.u64);
    return static_cast<double>(v.i64);
}

ColType windowOutputType(const WindowSpec& w, ColType inputType) {
    switch (w.op) {
        case WindowOp::RowNumber:
        case WindowOp::Rank:
        case WindowOp::DenseRank:
            return ColType::I64;
        case WindowOp::RollingAvg:
            return ColType::F64;
        case WindowOp::Delta:
        case WindowOp::CumSum:
        case WindowOp::RollingSum:
            return colTypeIsFloat(inputType) ? ColType::F64 : ColType::F64;
        case WindowOp::Lag:
        case WindowOp::Lead:
        case WindowOp::RollingMin:
        case WindowOp::RollingMax:
            return inputType;
    }
    return ColType::F64;
}

uint32_t cloneExprInto(const ExprArena& src, uint32_t id, ExprArena& dst) {
    if (id == kInvalidExpr || id >= src.nodes.size()) return kInvalidExpr;
    ExprNode n = src.nodes[id];
    n.lhs = cloneExprInto(src, n.lhs, dst);
    n.rhs = cloneExprInto(src, n.rhs, dst);
    n.third = cloneExprInto(src, n.third, dst);
    dst.nodes.push_back(std::move(n));
    return static_cast<uint32_t>(dst.nodes.size() - 1);
}

}  // namespace

std::shared_ptr<Table> evaluateWindows(const TableSnapshot& snap,
                                       std::span<const WindowSpec> windows,
                                       std::string* outError) {
    const size_t nCols = snap.columnCount();
    std::vector<ColumnDef> outSchema = snap.schema.columns;

    std::vector<int> inputColIndices(windows.size(), -1);
    for (size_t wi = 0; wi < windows.size(); ++wi) {
        const auto& w = windows[wi];
        const bool needsInput =
            w.op != WindowOp::RowNumber && w.op != WindowOp::Rank && w.op != WindowOp::DenseRank;
        ColType inType = ColType::F64;
        if (needsInput) {
            int ic = snap.findColumn(w.inputCol);
            if (ic < 0) {
                if (outError) *outError = "window unknown inputCol: " + w.inputCol;
                return nullptr;
            }
            inputColIndices[wi] = ic;
            inType = snap.schema.columns[static_cast<size_t>(ic)].type;
        }
        outSchema.push_back(ColumnDef{w.alias, windowOutputType(w, inType)});
    }

    // Collect alive RowLocs once in scan order.
    std::vector<RowLoc> rows;
    rows.reserve(snap.rowCount());
    for (uint32_t ci = 0; ci < snap.chunks.size(); ++ci) {
        const auto& fc = snap.chunks[ci];
        for (uint32_t r = 0; r < fc.rowCount; ++r) {
            if (fc.isAlive(r)) rows.push_back(RowLoc{ci, r});
        }
    }
    const size_t nRows = rows.size();

    std::vector<std::vector<ScalarValue>> winCols(
        windows.size(), std::vector<ScalarValue>(nRows, ScalarValue::makeNull()));

    for (size_t wi = 0; wi < windows.size(); ++wi) {
        const WindowSpec& w = windows[wi];
        std::vector<size_t> partCols;
        for (const auto& pn : w.partitionBy) {
            int c = snap.findColumn(pn);
            if (c < 0) {
                if (outError) *outError = "window unknown partitionBy col: " + pn;
                return nullptr;
            }
            partCols.push_back(static_cast<size_t>(c));
        }

        std::vector<std::pair<size_t, bool>> ordCols;
        for (const auto& ok : w.orderBy) {
            int c = snap.findColumn(ok.colName);
            if (c < 0) {
                if (outError) *outError = "window unknown orderBy col: " + ok.colName;
                return nullptr;
            }
            ordCols.emplace_back(static_cast<size_t>(c), ok.descending);
        }

        // Partition rows by partition key values (maintaining a single partition if empty).
        std::vector<std::vector<size_t>> partitions;
        if (partCols.empty()) {
            std::vector<size_t> all(nRows);
            for (size_t i = 0; i < nRows; ++i) all[i] = i;
            partitions.push_back(std::move(all));
        } else {
            std::unordered_map<uint64_t, std::vector<size_t>> buckets;
            std::vector<uint64_t> keyOrder;
            for (size_t ri = 0; ri < nRows; ++ri) {
                const RowLoc loc = rows[ri];
                uint64_t h = 0x9e3779b97f4a7c15ULL;
                for (size_t pc : partCols) {
                    ScalarValue sv = snap.getCell(pc, loc.chunkIdx, loc.rowIdx);
                    uint64_t ch = sv.isNull ? 0ULL
                                            : (sv.type == ColType::String ? hashBytes(sv.str.data(), sv.str.size())
                                                                          : (sv.u64 ^ static_cast<uint64_t>(sv.i64)));
                    h = combineHash64(h, ch);
                }
                auto [it, ins] = buckets.emplace(h, std::vector<size_t>{});
                if (ins) keyOrder.push_back(h);
                it->second.push_back(ri);
            }
            partitions.reserve(keyOrder.size());
            for (uint64_t h : keyOrder) {
                partitions.push_back(std::move(buckets[h]));
            }
        }

        const int inCol = inputColIndices[wi];
        for (auto& part : partitions) {
            if (!ordCols.empty()) {
                std::stable_sort(part.begin(), part.end(), [&](size_t a, size_t b) {
                    const RowLoc la = rows[a];
                    const RowLoc lb = rows[b];
                    for (const auto& [colIdx, desc] : ordCols) {
                        int c = cmpScalar(snap.getCell(colIdx, la.chunkIdx, la.rowIdx),
                                          snap.getCell(colIdx, lb.chunkIdx, lb.rowIdx));
                        if (c != 0) return desc ? (c > 0) : (c < 0);
                    }
                    return a < b;
                });
            }

            const size_t pn = part.size();
            double cumSum = 0.0;
            int64_t denseRank = 0;
            int64_t lastRank = 0;

            for (size_t pi = 0; pi < pn; ++pi) {
                const size_t rowIdx = part[pi];
                const RowLoc loc = rows[rowIdx];

                auto peersWithPrev = [&](size_t idxA, size_t idxB) -> bool {
                    const RowLoc la = rows[idxA];
                    const RowLoc lb = rows[idxB];
                    for (const auto& [colIdx, _] : ordCols) {
                        if (cmpScalar(snap.getCell(colIdx, la.chunkIdx, la.rowIdx),
                                      snap.getCell(colIdx, lb.chunkIdx, lb.rowIdx)) != 0) {
                            return false;
                        }
                    }
                    return true;
                };

                switch (w.op) {
                    case WindowOp::RowNumber:
                        winCols[wi][rowIdx] = ScalarValue::makeI64(static_cast<int64_t>(pi + 1));
                        break;
                    case WindowOp::Rank:
                        if (pi == 0 || ordCols.empty() || !peersWithPrev(part[pi - 1], rowIdx)) {
                            lastRank = static_cast<int64_t>(pi + 1);
                        }
                        winCols[wi][rowIdx] = ScalarValue::makeI64(lastRank);
                        break;
                    case WindowOp::DenseRank:
                        if (pi == 0 || ordCols.empty() || !peersWithPrev(part[pi - 1], rowIdx)) {
                            ++denseRank;
                        }
                        winCols[wi][rowIdx] = ScalarValue::makeI64(denseRank);
                        break;
                    case WindowOp::Lag: {
                        const ptrdiff_t target = static_cast<ptrdiff_t>(pi) - w.offset;
                        if (target >= 0 && static_cast<size_t>(target) < pn) {
                            const RowLoc tloc = rows[part[static_cast<size_t>(target)]];
                            winCols[wi][rowIdx] = snap.getCell(static_cast<size_t>(inCol), tloc.chunkIdx, tloc.rowIdx);
                        } else {
                            winCols[wi][rowIdx] = w.defaultValue;
                        }
                        break;
                    }
                    case WindowOp::Lead: {
                        const ptrdiff_t target = static_cast<ptrdiff_t>(pi) + w.offset;
                        if (target >= 0 && static_cast<size_t>(target) < pn) {
                            const RowLoc tloc = rows[part[static_cast<size_t>(target)]];
                            winCols[wi][rowIdx] = snap.getCell(static_cast<size_t>(inCol), tloc.chunkIdx, tloc.rowIdx);
                        } else {
                            winCols[wi][rowIdx] = w.defaultValue;
                        }
                        break;
                    }
                    case WindowOp::Delta: {
                        const ptrdiff_t prev = static_cast<ptrdiff_t>(pi) - w.offset;
                        ScalarValue cur = snap.getCell(static_cast<size_t>(inCol), loc.chunkIdx, loc.rowIdx);
                        if (cur.isNull || prev < 0 || static_cast<size_t>(prev) >= pn) {
                            winCols[wi][rowIdx] = w.defaultValue;
                        } else {
                            const RowLoc ploc = rows[part[static_cast<size_t>(prev)]];
                            ScalarValue pv = snap.getCell(static_cast<size_t>(inCol), ploc.chunkIdx, ploc.rowIdx);
                            if (pv.isNull) {
                                winCols[wi][rowIdx] = w.defaultValue;
                            } else {
                                winCols[wi][rowIdx] = ScalarValue::makeF64(asDouble(cur) - asDouble(pv));
                            }
                        }
                        break;
                    }
                    case WindowOp::CumSum: {
                        ScalarValue cur = snap.getCell(static_cast<size_t>(inCol), loc.chunkIdx, loc.rowIdx);
                        if (!cur.isNull) cumSum += asDouble(cur);
                        winCols[wi][rowIdx] = ScalarValue::makeF64(cumSum);
                        break;
                    }
                    case WindowOp::RollingSum:
                    case WindowOp::RollingAvg:
                    case WindowOp::RollingMin:
                    case WindowOp::RollingMax: {
                        const size_t lo = (pi > w.framePreceding) ? (pi - w.framePreceding) : 0;
                        const size_t hi = std::min(pn - 1, pi + w.frameFollowing);
                        double sum = 0.0;
                        size_t cnt = 0;
                        bool hasExt = false;
                        ScalarValue extVal = ScalarValue::makeNull();
                        for (size_t fi = lo; fi <= hi; ++fi) {
                            const RowLoc floc = rows[part[fi]];
                            ScalarValue fv = snap.getCell(static_cast<size_t>(inCol), floc.chunkIdx, floc.rowIdx);
                            if (fv.isNull) continue;
                            if (w.op == WindowOp::RollingSum || w.op == WindowOp::RollingAvg) {
                                sum += asDouble(fv);
                                ++cnt;
                            } else if (w.op == WindowOp::RollingMin) {
                                if (!hasExt || cmpScalar(fv, extVal) < 0) {
                                    extVal = fv;
                                    hasExt = true;
                                }
                            } else {
                                if (!hasExt || cmpScalar(fv, extVal) > 0) {
                                    extVal = fv;
                                    hasExt = true;
                                }
                            }
                        }
                        if (w.op == WindowOp::RollingSum) {
                            winCols[wi][rowIdx] = ScalarValue::makeF64(sum);
                        } else if (w.op == WindowOp::RollingAvg) {
                            winCols[wi][rowIdx] = cnt > 0 ? ScalarValue::makeF64(sum / static_cast<double>(cnt))
                                                          : ScalarValue::makeNull();
                        } else {
                            winCols[wi][rowIdx] = extVal;
                        }
                        break;
                    }
                }
            }
        }
    }

    auto outTbl = std::make_shared<Table>(std::move(outSchema));
    outTbl->setSharedDict(snap.dict);
    std::vector<ScalarValue> rowBuf(nCols + windows.size());
    for (size_t ri = 0; ri < nRows; ++ri) {
        const RowLoc loc = rows[ri];
        for (size_t c = 0; c < nCols; ++c) {
            rowBuf[c] = snap.getCell(c, loc.chunkIdx, loc.rowIdx);
        }
        for (size_t wi = 0; wi < windows.size(); ++wi) {
            rowBuf[nCols + wi] = winCols[wi][ri];
        }
        outTbl->appendRow(rowBuf);
    }
    return outTbl;
}

std::shared_ptr<Table> materializeDerivedColumns(const TableSnapshot& snap,
                                                 std::span<const DerivedColumnSpec> specs,
                                                 bool useJit,
                                                 std::string* outError) {
    QueryPlan plan;
    for (size_t c = 0; c < snap.columnCount(); ++c) {
        const auto& def = snap.schema.columns[c];
        uint32_t ce = plan.exprs.col(def.name, 0);
        plan.selectItems.push_back(SelectItem{def.name, ce, def.type});
    }
    for (const auto& s : specs) {
        uint32_t mapped = cloneExprInto(s.exprs, s.rootExpr, plan.exprs);
        if (mapped == kInvalidExpr) {
            if (outError) *outError = "invalid derived column expression for: " + s.name;
            return nullptr;
        }
        plan.selectItems.push_back(SelectItem{s.name, mapped, s.outputType});
    }
    ExecOptions opts;
    opts.useJit = useJit;
    auto res = executeQuery(snap, std::move(plan), opts);
    if (!res.ok) {
        if (outError) *outError = res.error;
        return nullptr;
    }
    return res.table;
}

namespace detail {

std::shared_ptr<Table> applyWindowStageAndTail(const TableSnapshot& preWindowSnap,
                                               std::vector<WindowSpec> windows,
                                               ExprArena exprs,
                                               std::vector<OrderByItem> orderBy,
                                               int64_t limit,
                                               int64_t offset,
                                               bool useJit,
                                               bool useParallel,
                                               std::string* outError) {
    auto windowed = evaluateWindows(preWindowSnap, windows, outError);
    if (!windowed) return nullptr;
    if (orderBy.empty() && limit < 0 && offset <= 0) return windowed;

    QueryPlan tailPlan;
    tailPlan.exprs = std::move(exprs);
    for (auto& node : tailPlan.exprs.nodes) {
        node.resolvedCol = -1;
        node.tableSide = 0;
    }
    tailPlan.orderBy = std::move(orderBy);
    tailPlan.limit = limit;
    tailPlan.offset = offset;
    ExecOptions opts;
    opts.useJit = useJit;
    opts.useParallel = useParallel;
    auto tailSnap = windowed->snapshot();
    auto res = executeQuery(*tailSnap, std::move(tailPlan), opts);
    if (!res.ok) {
        if (outError) *outError = res.error;
        return nullptr;
    }
    return res.table;
}

}  // namespace detail

}  // namespace brotable
