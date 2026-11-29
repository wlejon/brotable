#include "brotable/table_graph.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <stack>
#include <unordered_set>

namespace brotable {

namespace {

bool isIntOrDictCol(ColType t) {
    return t == ColType::I32 || t == ColType::U32 || t == ColType::I64 ||
           t == ColType::U64 || t == ColType::Dict;
}

bool readNodeId(const ColumnChunk& col, uint32_t row, int64_t& out) {
    if (col.isNull(row)) return false;
    switch (col.type()) {
        case ColType::I32: out = col.as<int32_t>()[row]; return true;
        case ColType::U32:
        case ColType::Dict: out = static_cast<int64_t>(col.as<uint32_t>()[row]); return true;
        case ColType::I64: out = col.as<int64_t>()[row]; return true;
        case ColType::U64: out = static_cast<int64_t>(col.as<uint64_t>()[row]); return true;
        default: return false;
    }
}

double readWeight(const ColumnChunk* col, uint32_t row) {
    if (!col || col->isNull(row)) return 1.0;
    switch (col->type()) {
        case ColType::F64: return col->as<double>()[row];
        case ColType::F32: return static_cast<double>(col->as<float>()[row]);
        case ColType::I32: return static_cast<double>(col->as<int32_t>()[row]);
        case ColType::U32:
        case ColType::Dict: return static_cast<double>(col->as<uint32_t>()[row]);
        case ColType::I64: return static_cast<double>(col->as<int64_t>()[row]);
        case ColType::U64: return static_cast<double>(col->as<uint64_t>()[row]);
        case ColType::Bool: return col->as<uint8_t>()[row] ? 1.0 : 0.0;
        default: return 1.0;
    }
}

}  // namespace

std::shared_ptr<Table> TraversalResult::toTable() const {
    auto tbl = std::make_shared<Table>(std::vector<ColumnDef>{
        {"node_id", ColType::I64},
        {"depth", ColType::U32},
        {"parent_id", ColType::I64},
    });
    const size_t n = nodes.size();
    std::vector<int64_t> pVec(n);
    for (size_t i = 0; i < n; ++i) {
        pVec[i] = i < parents.size() ? parents[i] : nodes[i];
    }
    const void* ptrs[3] = {
        nodes.data(),
        depths.data(),
        pVec.data(),
    };
    if (n > 0) tbl->appendTypedBatch(static_cast<uint32_t>(n), ptrs);
    return tbl;
}

std::shared_ptr<Table> ComponentResult::toTable() const {
    auto tbl = std::make_shared<Table>(std::vector<ColumnDef>{
        {"node_id", ColType::I64},
        {"component_id", ColType::U32},
        {"component_size", ColType::U32},
    });
    const size_t n = nodeIds.size();
    std::vector<uint32_t> szVec(n, 0);
    for (size_t i = 0; i < n; ++i) {
        const uint32_t cid = componentIds[i];
        szVec[i] = cid < componentSizes.size() ? componentSizes[cid] : 0;
    }
    const void* ptrs[3] = {nodeIds.data(), componentIds.data(), szVec.data()};
    if (n > 0) tbl->appendTypedBatch(static_cast<uint32_t>(n), ptrs);
    return tbl;
}

std::shared_ptr<Table> DominatorResult::toTable() const {
    auto tbl = std::make_shared<Table>(std::vector<ColumnDef>{
        {"node_id", ColType::I64},
        {"idom", ColType::I64},
        {"dom_depth", ColType::U32},
        {"self_weight", ColType::F64},
        {"retained_weight", ColType::F64},
    });
    const size_t n = nodes.size();
    const void* ptrs[5] = {
        nodes.data(),
        idom.data(),
        domTreeDepth.data(),
        selfWeight.data(),
        retainedWeight.data(),
    };
    if (n > 0) tbl->appendTypedBatch(static_cast<uint32_t>(n), ptrs);
    return tbl;
}

std::shared_ptr<GraphIndex> GraphIndex::build(const TableSnapshot& edgeSnap,
                                            const GraphOptions& opts,
                                            std::string* outError) {
    auto g = std::make_shared<GraphIndex>();
    g->opts_ = opts;
    if (!g->buildFromSnapshot(edgeSnap, outError)) return nullptr;
    return g;
}

bool GraphIndex::refreshIfNeeded(const TableSnapshot& edgeSnap, std::string* outError) {
    if (builtVersion_ == edgeSnap.version) return true;
    return buildFromSnapshot(edgeSnap, outError);
}

bool GraphIndex::buildFromSnapshot(const TableSnapshot& edgeSnap, std::string* outError) {
    const int srcCol = edgeSnap.findColumn(opts_.srcCol);
    const int dstCol = edgeSnap.findColumn(opts_.dstCol);
    if (srcCol < 0 || dstCol < 0) {
        if (outError) *outError = "missing src/dst column in edge table";
        return false;
    }
    if (!isIntOrDictCol(edgeSnap.schema.columns[static_cast<size_t>(srcCol)].type) ||
        !isIntOrDictCol(edgeSnap.schema.columns[static_cast<size_t>(dstCol)].type)) {
        if (outError) *outError = "src/dst columns must be I32, U32, I64, or Dict";
        return false;
    }
    int weightCol = -1;
    if (!opts_.weightCol.empty()) {
        weightCol = edgeSnap.findColumn(opts_.weightCol);
        if (weightCol < 0) {
            if (outError) *outError = "missing weight column: " + opts_.weightCol;
            return false;
        }
    }

    useDenseMap_ = false;
    denseToId_.clear();
    denseIdMap_.clear();
    idToDense_.clear();
    outOffsets_.clear();
    outEdges_.clear();
    outTargetDense_.clear();
    inOffsets_.clear();
    inEdges_.clear();
    inSourceDense_.clear();
    edgeCount_ = 0;

    struct RawEdge {
        uint32_t u = 0;
        uint32_t v = 0;
        int64_t uId = 0;
        int64_t vId = 0;
        RowLoc loc{};
        double w = 1.0;
    };
    std::vector<RawEdge> raw;
    raw.reserve(edgeSnap.rowCount() * (opts_.directed ? 1u : 2u));

    int64_t minId = std::numeric_limits<int64_t>::max();
    int64_t maxId = std::numeric_limits<int64_t>::min();

    for (size_t ci = 0; ci < edgeSnap.chunks.size(); ++ci) {
        const auto& fc = edgeSnap.chunks[ci];
        if (fc.aliveCount == 0 || fc.rowCount == 0) continue;
        const ColumnChunk& sc = *fc.columns[static_cast<size_t>(srcCol)];
        const ColumnChunk& dc = *fc.columns[static_cast<size_t>(dstCol)];
        const ColumnChunk* wc = weightCol >= 0 ? fc.columns[static_cast<size_t>(weightCol)].get() : nullptr;
        for (uint32_t r = 0; r < fc.rowCount; ++r) {
            if (!fc.isAlive(r)) continue;
            int64_t uId = 0, vId = 0;
            if (!readNodeId(sc, r, uId) || !readNodeId(dc, r, vId)) continue;
            minId = std::min(minId, std::min(uId, vId));
            maxId = std::max(maxId, std::max(uId, vId));
            double w = readWeight(wc, r);
            RowLoc loc{static_cast<uint32_t>(ci), r};
            raw.push_back(RawEdge{0, 0, uId, vId, loc, w});
            if (!opts_.directed && uId != vId) {
                raw.push_back(RawEdge{0, 0, vId, uId, loc, w});
            }
            ++edgeCount_;
        }
    }

    if (!raw.empty() && minId >= 0 &&
        maxId <= std::max<int64_t>(4096, 4 * static_cast<int64_t>(raw.size()))) {
        useDenseMap_ = true;
        denseIdMap_.assign(static_cast<size_t>(maxId) + 1, kInvalidDense);
        denseToId_.reserve(std::min<size_t>(raw.size() * 2, static_cast<size_t>(maxId) + 1));
        for (RawEdge& e : raw) {
            const size_t ui = static_cast<size_t>(e.uId);
            if (denseIdMap_[ui] == kInvalidDense) {
                denseIdMap_[ui] = static_cast<uint32_t>(denseToId_.size());
                denseToId_.push_back(e.uId);
            }
            e.u = denseIdMap_[ui];

            const size_t vi = static_cast<size_t>(e.vId);
            if (denseIdMap_[vi] == kInvalidDense) {
                denseIdMap_[vi] = static_cast<uint32_t>(denseToId_.size());
                denseToId_.push_back(e.vId);
            }
            e.v = denseIdMap_[vi];
        }
    } else if (!raw.empty()) {
        idToDense_.reserve(raw.size());
        auto internVertex = [&](int64_t id) -> uint32_t {
            auto [it, inserted] = idToDense_.emplace(id, static_cast<uint32_t>(denseToId_.size()));
            if (inserted) denseToId_.push_back(id);
            return it->second;
        };
        for (RawEdge& e : raw) {
            e.u = internVertex(e.uId);
            e.v = internVertex(e.vId);
        }
    }

    const size_t n = denseToId_.size();
    outOffsets_.assign(n + 1, 0);
    for (const auto& e : raw) ++outOffsets_[e.u + 1];
    for (size_t i = 0; i < n; ++i) outOffsets_[i + 1] += outOffsets_[i];

    outEdges_.resize(raw.size());
    outTargetDense_.resize(raw.size());
    std::vector<uint32_t> outCursor = outOffsets_;
    for (const auto& e : raw) {
        const uint32_t pos = outCursor[e.u]++;
        outEdges_[pos] = EdgeRef{e.vId, e.loc, e.w};
        outTargetDense_[pos] = e.v;
    }

    if (opts_.buildReverse) {
        inOffsets_.assign(n + 1, 0);
        for (const auto& e : raw) ++inOffsets_[e.v + 1];
        for (size_t i = 0; i < n; ++i) inOffsets_[i + 1] += inOffsets_[i];

        inEdges_.resize(raw.size());
        inSourceDense_.resize(raw.size());
        std::vector<uint32_t> inCursor = inOffsets_;
        for (const auto& e : raw) {
            const uint32_t pos = inCursor[e.v]++;
            inEdges_[pos] = EdgeRef{e.uId, e.loc, e.w};
            inSourceDense_[pos] = e.u;
        }
    }

    builtVersion_ = edgeSnap.version;
    return true;
}

std::span<const EdgeRef> GraphIndex::neighborsOut(int64_t id) const {
    const uint32_t u = findDense(id);
    if (u == kInvalidDense) return {};
    return std::span<const EdgeRef>(outEdges_.data() + outOffsets_[u],
                                    outOffsets_[u + 1] - outOffsets_[u]);
}

std::span<const EdgeRef> GraphIndex::neighborsIn(int64_t id) const {
    if (!opts_.buildReverse) return {};
    const uint32_t v = findDense(id);
    if (v == kInvalidDense) return {};
    return std::span<const EdgeRef>(inEdges_.data() + inOffsets_[v],
                                    inOffsets_[v + 1] - inOffsets_[v]);
}

TraversalResult GraphIndex::bfs(std::span<const int64_t> roots,
                                uint32_t maxDepth,
                                bool reverse) const {
    TraversalResult res;
    if (reverse && !opts_.buildReverse) return res;
    const size_t n = denseToId_.size();
    std::vector<uint8_t> visited(n, 0);
    std::queue<uint32_t> q;

    std::vector<uint32_t> depth(n, 0);
    std::vector<int64_t> parent(n, 0);

    for (int64_t rid : roots) {
        const uint32_t u = findDense(rid);
        if (u == kInvalidDense) continue;
        if (visited[u]) continue;
        visited[u] = 1;
        depth[u] = 0;
        parent[u] = rid;
        q.push(u);
    }

    const auto& offsets = reverse ? inOffsets_ : outOffsets_;
    const auto& edges = reverse ? inEdges_ : outEdges_;
    const auto& nbrDense = reverse ? inSourceDense_ : outTargetDense_;

    while (!q.empty()) {
        const uint32_t u = q.front();
        q.pop();
        const int64_t uId = denseToId_[u];
        res.nodes.push_back(uId);
        res.depths.push_back(depth[u]);
        res.parents.push_back(parent[u]);

        if (depth[u] >= maxDepth) continue;
        const uint32_t beg = offsets[u];
        const uint32_t end = offsets[u + 1];
        for (uint32_t ei = beg; ei < end; ++ei) {
            const uint32_t v = nbrDense[ei];
            if (!visited[v]) {
                visited[v] = 1;
                depth[v] = depth[u] + 1;
                parent[v] = uId;
                q.push(v);
            }
        }
    }
    return res;
}

PathResult GraphIndex::shortestPath(int64_t src, int64_t dst, bool weighted) const {
    PathResult res;
    const uint32_t s = findDense(src);
    const uint32_t t = findDense(dst);
    if (s == kInvalidDense || t == kInvalidDense) return res;
    if (s == t) {
        res.found = true;
        res.nodes = {src};
        res.totalWeight = 0.0;
        return res;
    }

    const size_t n = denseToId_.size();
    std::vector<uint32_t> prevNode(n, UINT32_MAX);
    std::vector<RowLoc> prevEdge(n);

    if (!weighted) {
        std::vector<uint8_t> visited(n, 0);
        std::queue<uint32_t> q;
        visited[s] = 1;
        q.push(s);
        bool hit = false;
        while (!q.empty() && !hit) {
            uint32_t u = q.front();
            q.pop();
            for (uint32_t ei = outOffsets_[u]; ei < outOffsets_[u + 1]; ++ei) {
                uint32_t v = outTargetDense_[ei];
                if (!visited[v]) {
                    visited[v] = 1;
                    prevNode[v] = u;
                    prevEdge[v] = outEdges_[ei].edgeLoc;
                    if (v == t) {
                        hit = true;
                        break;
                    }
                    q.push(v);
                }
            }
        }
        if (!hit) return res;
    } else {
        constexpr double kInf = std::numeric_limits<double>::infinity();
        std::vector<double> dist(n, kInf);
        using Item = std::pair<double, uint32_t>;
        std::priority_queue<Item, std::vector<Item>, std::greater<Item>> pq;
        dist[s] = 0.0;
        pq.push({0.0, s});
        while (!pq.empty()) {
            auto [d, u] = pq.top();
            pq.pop();
            if (d > dist[u]) continue;
            if (u == t) break;
            for (uint32_t ei = outOffsets_[u]; ei < outOffsets_[u + 1]; ++ei) {
                const uint32_t v = outTargetDense_[ei];
                const double w = std::max(0.0, outEdges_[ei].weight);
                if (d + w < dist[v]) {
                    dist[v] = d + w;
                    prevNode[v] = u;
                    prevEdge[v] = outEdges_[ei].edgeLoc;
                    pq.push({dist[v], v});
                }
            }
        }
        if (!std::isfinite(dist[t])) return res;
        res.totalWeight = dist[t];
    }

    res.found = true;
    std::vector<int64_t> revNodes;
    std::vector<RowLoc> revEdges;
    for (uint32_t cur = t; cur != s; cur = prevNode[cur]) {
        revNodes.push_back(denseToId_[cur]);
        revEdges.push_back(prevEdge[cur]);
    }
    revNodes.push_back(src);
    std::reverse(revNodes.begin(), revNodes.end());
    std::reverse(revEdges.begin(), revEdges.end());
    res.nodes = std::move(revNodes);
    res.edgeLocs = std::move(revEdges);
    if (!weighted) {
        res.totalWeight = static_cast<double>(res.edgeLocs.size());
    }
    return res;
}

ComponentResult GraphIndex::connectedComponents(bool weaklyConnected) const {
    ComponentResult res;
    const size_t n = denseToId_.size();
    res.nodeIds = denseToId_;
    res.componentIds.assign(n, 0);
    if (n == 0) return res;

    if (weaklyConnected || !opts_.directed) {
        std::vector<uint8_t> visited(n, 0);
        std::queue<uint32_t> q;
        for (uint32_t start = 0; start < n; ++start) {
            if (visited[start]) continue;
            const uint32_t cid = static_cast<uint32_t>(res.componentCount++);
            uint32_t sz = 0;
            visited[start] = 1;
            q.push(start);
            while (!q.empty()) {
                uint32_t u = q.front();
                q.pop();
                res.componentIds[u] = cid;
                ++sz;
                for (uint32_t ei = outOffsets_[u]; ei < outOffsets_[u + 1]; ++ei) {
                    uint32_t v = outTargetDense_[ei];
                    if (!visited[v]) {
                        visited[v] = 1;
                        q.push(v);
                    }
                }
                if (opts_.buildReverse) {
                    for (uint32_t ei = inOffsets_[u]; ei < inOffsets_[u + 1]; ++ei) {
                        uint32_t v = inSourceDense_[ei];
                        if (!visited[v]) {
                            visited[v] = 1;
                            q.push(v);
                        }
                    }
                }
            }
            res.componentSizes.push_back(sz);
        }
        return res;
    }

    // Strongly connected components (Tarjan iterative).
    std::vector<int32_t> index(n, -1), lowlink(n, 0);
    std::vector<uint8_t> onStack(n, 0);
    std::vector<uint32_t> sccStack;
    sccStack.reserve(std::min<size_t>(n, 4096));
    int32_t nextIdx = 0;

    struct Frame { uint32_t u; uint32_t ei; };
    std::vector<Frame> callStack;
    callStack.reserve(std::min<size_t>(n, 4096));

    for (uint32_t root = 0; root < n; ++root) {
        if (index[root] != -1) continue;
        index[root] = lowlink[root] = nextIdx++;
        sccStack.push_back(root);
        onStack[root] = 1;
        callStack.push_back({root, outOffsets_[root]});

        while (!callStack.empty()) {
            Frame& top = callStack.back();
            uint32_t u = top.u;
            if (top.ei < outOffsets_[u + 1]) {
                uint32_t v = outTargetDense_[top.ei++];
                if (index[v] == -1) {
                    index[v] = lowlink[v] = nextIdx++;
                    sccStack.push_back(v);
                    onStack[v] = 1;
                    callStack.push_back({v, outOffsets_[v]});
                } else if (onStack[v]) {
                    lowlink[u] = std::min(lowlink[u], index[v]);
                }
            } else {
                if (lowlink[u] == index[u]) {
                    const uint32_t cid = static_cast<uint32_t>(res.componentCount++);
                    uint32_t sz = 0;
                    while (true) {
                        uint32_t w = sccStack.back();
                        sccStack.pop_back();
                        onStack[w] = 0;
                        res.componentIds[w] = cid;
                        ++sz;
                        if (w == u) break;
                    }
                    res.componentSizes.push_back(sz);
                }
                uint32_t finished = u;
                callStack.pop_back();
                if (!callStack.empty()) {
                    uint32_t parent = callStack.back().u;
                    lowlink[parent] = std::min(lowlink[parent], lowlink[finished]);
                }
            }
        }
    }
    return res;
}

DominatorResult GraphIndex::dominators(int64_t root,
                                       const TableSnapshot* nodeSnap,
                                       std::string_view nodeIdCol,
                                       std::string_view selfWeightCol) const {
    DominatorResult res;
    res.root = root;
    const uint32_t rootDense = findDense(root);
    if (rootDense == kInvalidDense) return res;

    const size_t n = denseToId_.size();
    // 1. Collect reachable subgraph from root via iterative DFS postorder.
    std::vector<uint8_t> seen(n, 0);
    std::vector<uint32_t> postOrder;
    postOrder.reserve(n);
    struct DfsFrame { uint32_t u; uint32_t ei; };
    std::vector<DfsFrame> stk;
    stk.reserve(std::min<size_t>(n, 4096));
    seen[rootDense] = 1;
    stk.push_back({rootDense, outOffsets_[rootDense]});
    while (!stk.empty()) {
        auto& f = stk.back();
        if (f.ei < outOffsets_[f.u + 1]) {
            uint32_t v = outTargetDense_[f.ei++];
            if (!seen[v]) {
                seen[v] = 1;
                stk.push_back({v, outOffsets_[v]});
            }
        } else {
            postOrder.push_back(f.u);
            stk.pop_back();
        }
    }

    // Reverse post-order index: rpo[0] == root, smaller RPO precedes dominated nodes.
    const uint32_t m = static_cast<uint32_t>(postOrder.size());
    std::vector<uint32_t> rpoToDense(m);
    std::vector<int32_t> denseToRpo(n, -1);
    for (uint32_t i = 0; i < m; ++i) {
        const uint32_t d = postOrder[m - 1 - i];
        rpoToDense[i] = d;
        denseToRpo[d] = static_cast<int32_t>(i);
    }

    // Build flat CSR reachable predecessors in RPO space (avoids m heap vectors).
    std::vector<uint32_t> predOffsets(m + 1, 0);
    for (uint32_t ru = 0; ru < m; ++ru) {
        const uint32_t du = rpoToDense[ru];
        for (uint32_t ei = outOffsets_[du]; ei < outOffsets_[du + 1]; ++ei) {
            const int32_t rv = denseToRpo[outTargetDense_[ei]];
            if (rv > 0) ++predOffsets[static_cast<size_t>(rv) + 1];
        }
    }
    for (uint32_t i = 0; i < m; ++i) predOffsets[i + 1] += predOffsets[i];
    std::vector<uint32_t> predNodes(predOffsets[m]);
    std::vector<uint32_t> predCursor = predOffsets;
    for (uint32_t ru = 0; ru < m; ++ru) {
        const uint32_t du = rpoToDense[ru];
        for (uint32_t ei = outOffsets_[du]; ei < outOffsets_[du + 1]; ++ei) {
            const int32_t rv = denseToRpo[outTargetDense_[ei]];
            if (rv > 0) {  // ignore edges back to root (ru==0) for predecessor list
                predNodes[predCursor[static_cast<size_t>(rv)]++] = ru;
            }
        }
    }

    // 2. Cooper-Harvey-Kennedy iterative dominator algorithm.
    std::vector<int32_t> idomRpo(m, -1);
    idomRpo[0] = 0;

    auto intersect = [&](int32_t b1, int32_t b2) -> int32_t {
        int32_t f1 = b1, f2 = b2;
        while (f1 != f2) {
            while (f1 > f2) f1 = idomRpo[static_cast<size_t>(f1)];
            while (f2 > f1) f2 = idomRpo[static_cast<size_t>(f2)];
        }
        return f1;
    };

    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t b = 1; b < m; ++b) {
            int32_t newIdom = -1;
            const uint32_t peEnd = predOffsets[b + 1];
            for (uint32_t pe = predOffsets[b]; pe < peEnd; ++pe) {
                const uint32_t p = predNodes[pe];
                if (idomRpo[p] != -1) {
                    if (newIdom == -1) {
                        newIdom = static_cast<int32_t>(p);
                    } else {
                        newIdom = intersect(static_cast<int32_t>(p), newIdom);
                    }
                }
            }
            if (newIdom != -1 && idomRpo[b] != newIdom) {
                idomRpo[b] = newIdom;
                changed = true;
            }
        }
    }

    // 3. Read self weights from optional nodeSnap.
    std::vector<double> selfW(m, 0.0);
    if (nodeSnap && !selfWeightCol.empty()) {
        int idCol = nodeSnap->findColumn(nodeIdCol);
        int wCol = nodeSnap->findColumn(selfWeightCol);
        if (idCol >= 0 && wCol >= 0) {
            for (const auto& fc : nodeSnap->chunks) {
                if (fc.aliveCount == 0) continue;
                const ColumnChunk& ic = *fc.columns[static_cast<size_t>(idCol)];
                const ColumnChunk& wc = *fc.columns[static_cast<size_t>(wCol)];
                for (uint32_t r = 0; r < fc.rowCount; ++r) {
                    if (!fc.isAlive(r)) continue;
                    int64_t nid = 0;
                    if (!readNodeId(ic, r, nid)) continue;
                    const uint32_t d = findDense(nid);
                    if (d == kInvalidDense) continue;
                    const int32_t rpo = denseToRpo[d];
                    if (rpo >= 0) {
                        selfW[static_cast<size_t>(rpo)] = readWeight(&wc, r);
                    }
                }
            }
        }
    }

    std::vector<double> retainedW = selfW;
    for (uint32_t b = m; b > 1; --b) {
        const uint32_t idx = b - 1;
        const int32_t parentRpo = idomRpo[idx];
        if (parentRpo >= 0 && parentRpo != static_cast<int32_t>(idx)) {
            retainedW[static_cast<size_t>(parentRpo)] += retainedW[idx];
        }
    }

    std::vector<uint32_t> domDepth(m, 0);
    for (uint32_t b = 1; b < m; ++b) {
        const int32_t parentRpo = idomRpo[b];
        if (parentRpo >= 0) domDepth[b] = domDepth[static_cast<size_t>(parentRpo)] + 1;
    }

    res.nodes.resize(m);
    res.idom.resize(m);
    res.domTreeDepth = std::move(domDepth);
    res.selfWeight = std::move(selfW);
    res.retainedWeight = std::move(retainedW);
    for (uint32_t b = 0; b < m; ++b) {
        res.nodes[b] = denseToId_[rpoToDense[b]];
        res.idom[b] = denseToId_[rpoToDense[static_cast<size_t>(idomRpo[b])]];
    }
    return res;
}

TopoResult GraphIndex::topologicalSort() const {
    TopoResult res;
    const size_t n = denseToId_.size();
    std::vector<uint32_t> indeg(n, 0);
    for (uint32_t d : outTargetDense_) ++indeg[d];

    std::queue<uint32_t> q;
    for (uint32_t i = 0; i < n; ++i) {
        if (indeg[i] == 0) q.push(i);
    }

    res.order.reserve(n);
    while (!q.empty()) {
        uint32_t u = q.front();
        q.pop();
        res.order.push_back(denseToId_[u]);
        for (uint32_t ei = outOffsets_[u]; ei < outOffsets_[u + 1]; ++ei) {
            uint32_t v = outTargetDense_[ei];
            if (--indeg[v] == 0) q.push(v);
        }
    }
    res.hasCycle = (res.order.size() != n);
    return res;
}

std::vector<RowLoc> GraphIndex::subgraphEdges(std::span<const int64_t> nodeIds, bool induced) const {
    std::vector<RowLoc> locs;
    std::unordered_set<uint32_t> selected;
    selected.reserve(nodeIds.size());
    for (int64_t nid : nodeIds) {
        const uint32_t d = findDense(nid);
        if (d != kInvalidDense) selected.insert(d);
    }

    for (uint32_t u : selected) {
        for (uint32_t ei = outOffsets_[u]; ei < outOffsets_[u + 1]; ++ei) {
            if (!induced || selected.count(outTargetDense_[ei]) > 0) {
                locs.push_back(outEdges_[ei].edgeLoc);
            }
        }
    }
    std::sort(locs.begin(), locs.end(), [](RowLoc a, RowLoc b) {
        return a.chunkIdx != b.chunkIdx ? a.chunkIdx < b.chunkIdx : a.rowIdx < b.rowIdx;
    });
    locs.erase(std::unique(locs.begin(), locs.end()), locs.end());
    return locs;
}

}  // namespace brotable
