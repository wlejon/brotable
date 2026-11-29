#pragma once

#include "brotable/query_exec.h"
#include "brotable/query_ir.h"
#include "brotable/query_materialize.h"
#include "brotable/table.h"

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace brotable {

struct ReactiveRefreshResult {
    std::shared_ptr<Table> table;
    bool changed = false;
    uint64_t version = 0;
    size_t recomputedChunks = 0;
    size_t reusedChunks = 0;
    bool usedIncrementalAgg = false;
    bool usedIncrementalJoin = false;
};

/// Incrementally maintains query results across Table mutations by re-evaluating only dirty chunks
/// for filters, grouped/ungrouped aggregations, and left-side joins.
class ReactiveQuery {
public:
    ReactiveQuery(std::shared_ptr<Table> table, QueryPlan plan, ExecOptions opts = {});
    explicit ReactiveQuery(QueryPlan plan, ExecOptions opts = {});

    bool isDirty() const;
    uint64_t lastVersion() const { return lastVersion_; }
    const std::shared_ptr<Table>& latestResult() const { return lastResult_; }

    ReactiveRefreshResult refresh();
    ReactiveRefreshResult refreshFromSnapshot(const std::shared_ptr<const TableSnapshot>& snap);

private:
    struct PartialAgg {
        uint64_t count = 0;
        double sumF64 = 0.0;
        int64_t sumI64 = 0;
        bool hasExt = false;
        ScalarValue extVal = ScalarValue::makeNull();
    };

    struct ChunkGroupEntry {
        std::vector<ScalarValue> keys;
        uint64_t keyHash = 0;
        std::vector<PartialAgg> aggs;
    };

    struct CachedChunk {
        uint64_t chunkId = 0;
        uint64_t dirtyVersion = 0;
        uint32_t lastChunkIdx = UINT32_MAX;
        std::vector<uint32_t> matchRows;
        std::vector<ChunkGroupEntry> aggGroups;
        std::unordered_map<uint64_t, std::vector<size_t>> aggBuckets;
        std::vector<MatchPair> joinPairs;
    };

    ReactiveRefreshResult refreshIncrementalAgg(const std::shared_ptr<const TableSnapshot>& snap,
                                                const QueryPlan& boundPlan,
                                                const CompiledKernel* kernel);
    ReactiveRefreshResult refreshIncrementalJoin(const std::shared_ptr<const TableSnapshot>& snap,
                                                 const QueryPlan& boundPlan,
                                                 const CompiledKernel* kernel);

    std::shared_ptr<Table> table_;
    QueryPlan plan_;
    ExecOptions opts_;
    std::unordered_map<uint64_t, CachedChunk> cacheById_;
    const TableSnapshot* cachedRightPtr_ = nullptr;
    uint64_t cachedRightVersion_ = 0;
    std::unordered_map<uint64_t, std::vector<RowLoc>> rightHashMap_;
    bool hasRightHashMap_ = false;
    uint64_t lastVersion_ = 0;
    uint64_t lastStructureVersion_ = 0;
    const TableSnapshot* lastSnapPtr_ = nullptr;
    std::shared_ptr<Table> lastResult_;
};

}  // namespace brotable
