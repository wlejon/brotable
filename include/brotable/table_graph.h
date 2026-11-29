#pragma once

#include "brotable/table.h"
#include "brotable/table_types.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace brotable {

struct GraphOptions {
    std::string srcCol = "src";
    std::string dstCol = "dst";
    std::string weightCol;      // optional numeric edge weight column (defaults to 1.0)
    bool directed = true;
    bool buildReverse = true;
};

struct EdgeRef {
    int64_t neighbor = 0;
    RowLoc edgeLoc{};
    double weight = 1.0;
};

struct TraversalResult {
    std::vector<int64_t> nodes;
    std::vector<uint32_t> depths;
    std::vector<int64_t> parents;

    /// Returns a Table with columns (node_id: I64, depth: U32, parent_id: I64).
    std::shared_ptr<Table> toTable() const;
};

struct PathResult {
    bool found = false;
    std::vector<int64_t> nodes;
    std::vector<RowLoc> edgeLocs;
    double totalWeight = 0.0;
};

struct ComponentResult {
    size_t componentCount = 0;
    std::vector<int64_t> nodeIds;
    std::vector<uint32_t> componentIds;
    std::vector<uint32_t> componentSizes;

    /// Returns a Table with columns (node_id: I64, component_id: U32, component_size: U32).
    std::shared_ptr<Table> toTable() const;
};

struct DominatorResult {
    int64_t root = 0;
    std::vector<int64_t> nodes;
    std::vector<int64_t> idom;
    std::vector<uint32_t> domTreeDepth;
    std::vector<double> selfWeight;
    std::vector<double> retainedWeight;

    /// Returns a Table with columns:
    /// (node_id: I64, idom: I64, dom_depth: U32, self_weight: F64, retained_weight: F64).
    std::shared_ptr<Table> toTable() const;
};

struct TopoResult {
    bool hasCycle = false;
    std::vector<int64_t> order;
};

/// Compact CSR graph index over any edge table (src/dst integer or dict columns),
/// supporting O(1) adjacency lookup, BFS, shortest paths, SCC/WCC, topological sort,
/// and Cooper-Harvey-Kennedy dominator + retained-weight computation for heap/object graphs.
class GraphIndex {
public:
    static std::shared_ptr<GraphIndex> build(const TableSnapshot& edgeSnap,
                                             const GraphOptions& opts = {},
                                             std::string* outError = nullptr);

    /// Rebuilds CSR structures if `edgeSnap.version` differs from built version.
    bool refreshIfNeeded(const TableSnapshot& edgeSnap, std::string* outError = nullptr);

    uint64_t snapshotVersion() const { return builtVersion_; }
    const GraphOptions& options() const { return opts_; }
    size_t nodeCount() const { return denseToId_.size(); }
    size_t edgeCount() const { return edgeCount_; }
    bool hasNode(int64_t id) const noexcept { return findDense(id) != kInvalidDense; }

    std::span<const EdgeRef> neighborsOut(int64_t id) const;
    std::span<const EdgeRef> neighborsIn(int64_t id) const;
    uint32_t degreeOut(int64_t id) const { return static_cast<uint32_t>(neighborsOut(id).size()); }
    uint32_t degreeIn(int64_t id) const { return static_cast<uint32_t>(neighborsIn(id).size()); }

    TraversalResult bfs(std::span<const int64_t> roots,
                        uint32_t maxDepth = UINT32_MAX,
                        bool reverse = false) const;

    PathResult shortestPath(int64_t src, int64_t dst, bool weighted = false) const;

    ComponentResult connectedComponents(bool weaklyConnected = true) const;

    DominatorResult dominators(int64_t root,
                               const TableSnapshot* nodeSnap = nullptr,
                               std::string_view nodeIdCol = "id",
                               std::string_view selfWeightCol = "") const;

    TopoResult topologicalSort() const;

    std::vector<RowLoc> subgraphEdges(std::span<const int64_t> nodeIds, bool induced = true) const;

private:
    static constexpr uint32_t kInvalidDense = UINT32_MAX;

    uint32_t findDense(int64_t id) const noexcept {
        if (useDenseMap_) {
            if (id < 0) return kInvalidDense;
            const size_t idx = static_cast<size_t>(id);
            return idx < denseIdMap_.size() ? denseIdMap_[idx] : kInvalidDense;
        }
        auto it = idToDense_.find(id);
        return it == idToDense_.end() ? kInvalidDense : it->second;
    }

    bool buildFromSnapshot(const TableSnapshot& edgeSnap, std::string* outError);

    GraphOptions opts_;
    uint64_t builtVersion_ = 0;
    size_t edgeCount_ = 0;
    bool useDenseMap_ = false;
    std::vector<int64_t> denseToId_;
    std::vector<uint32_t> denseIdMap_;
    std::unordered_map<int64_t, uint32_t> idToDense_;

    // CSR adjacency using dense vertex indices inside denseNbrs_ alongside public EdgeRef spans.
    std::vector<uint32_t> outOffsets_;
    std::vector<EdgeRef> outEdges_;
    std::vector<uint32_t> outTargetDense_;

    std::vector<uint32_t> inOffsets_;
    std::vector<EdgeRef> inEdges_;
    std::vector<uint32_t> inSourceDense_;
};

}  // namespace brotable
