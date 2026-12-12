#pragma once

// bro.table's natives: the handles behind its classes and the helpers its
// files share. The host's half is include/brotable/api.h.

#include "args.h"
#include "embed/embed.h"
#include "runtime/heap.h"
#include <brotable/api.h>
#include <brotable/query_exec.h>
#include <brotable/query_ir.h>
#include <brotable/table.h>

#include <brokernel/api.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace brotable::api {

inline bool isJsArray(Value v) {
    return v.isObject() &&
           v.asObject<bronze::HeapObjectHeader>()->flags == bronze::HeapKind::Array;
}

/// Immutable expression AST node held by JS ExprRef handles.
struct JsExprNode {
    brotable::ExprOp op = brotable::ExprOp::Const;
    std::shared_ptr<const JsExprNode> lhs;
    std::shared_ptr<const JsExprNode> rhs;
    std::shared_ptr<const JsExprNode> third;
    uint32_t tableSide = 0;
    std::string colName;
    brotable::ScalarValue literal;
};

struct JsAggNode {
    brotable::AggSpec::Kind kind = brotable::AggSpec::Kind::Count;
    std::string alias;
    std::shared_ptr<const JsExprNode> expr;  // nullptr for count()
};

struct HostTableHandle {
    std::shared_ptr<brotable::Table> table;
};

struct HostTableSnapshotHandle {
    std::shared_ptr<const brotable::TableSnapshot> snapshot;
};

struct HostExprHandle {
    std::shared_ptr<const JsExprNode> expr;
};

struct HostAggHandle {
    JsAggNode agg;
};

struct HostQueryBuilder {
    std::shared_ptr<brotable::Table> mutableSource;
    std::shared_ptr<const brotable::TableSnapshot> snapshotSource;

    std::vector<std::shared_ptr<const JsExprNode>> filters;
    struct JoinCfg {
        brotable::JoinSpec::Kind kind = brotable::JoinSpec::Kind::None;
        std::shared_ptr<const brotable::TableSnapshot> rightSnap;
        std::vector<std::string> leftKeys;
        std::vector<std::string> rightKeys;
    } join;

    struct SelectCfg {
        std::string alias;
        std::shared_ptr<const JsExprNode> expr;
    };
    std::vector<SelectCfg> selects;

    std::vector<std::string> groupCols;
    std::vector<JsAggNode> aggs;

    struct OrderCfg {
        std::shared_ptr<const JsExprNode> expr;
        bool descending = false;
    };
    std::vector<OrderCfg> orderBy;

    brotable::SpatialFilterSpec spatial;
    std::vector<brotable::WindowSpec> windows;

    int64_t limit = -1;
    int64_t offset = 0;
};

/// Ensures all HostClass prototypes for Table, TableSnapshot, Expr, Agg, QueryBuilder are installed in current realm.
void ensureTableClassesInstalled();

/// Helper conversions between JS Value and ScalarValue.
brotable::ScalarValue jsValueToScalar(Value v, brotable::ColType targetType,
                                        bool hasTarget = true);
Value scalarToJsValue(const brotable::ScalarValue& sv);

/// Attaches Table / Expr / Agg / QueryBuilder HostClass definitions & populates `ns` object.
void populateQueryNamespace(ev::ObjectBuilder& ns);

/// Starts a QueryBuilder targeting a mutable table or frozen snapshot.
Value createQueryBuilderValue(std::shared_ptr<brotable::Table> mutableTbl,
                              std::shared_ptr<const brotable::TableSnapshot> frozenSnap);

/// Helper methods called by both Table.prototype and TableSnapshot.prototype.
Value tableRowsToJsArray(const brotable::TableSnapshot& snap);
Value tableRowToJsObject(const brotable::TableSnapshot& snap, uint32_t chunkIdx, uint32_t rowIdx);
Value chunkColumnTypedView(const brotable::ColumnChunk& colChunk,
                           const std::shared_ptr<const brotable::ColumnChunk>& keepAlive,
                           uint32_t rowCount, bool readOnly = false);

/// Parses `where(cond)` input (ExprRef or plain `{ col: literal }` filter object).
bool appendWhereCondition(Value condVal, std::vector<std::shared_ptr<const JsExprNode>>& out,
                          std::string& err);

/// Executes update/delete shorthand against a mutable Table using filter + patch.
Value applyTableUpdateDirect(const std::shared_ptr<brotable::Table>& tbl,
                             const std::vector<std::shared_ptr<const JsExprNode>>& filters,
                             Value patchObj,
                             const brotable::SpatialFilterSpec* spatial = nullptr,
                             brotable::ExecOptions opts = {});
Value applyTableDeleteDirect(const std::shared_ptr<brotable::Table>& tbl,
                             const std::vector<std::shared_ptr<const JsExprNode>>& filters,
                             const brotable::SpatialFilterSpec* spatial = nullptr,
                             brotable::ExecOptions opts = {});

/// Shared helpers & extension prototype hooks (native_table_ext.cpp).
HostQueryBuilder* hostQueryBuilderOf(Value val);
Value cloneQueryBuilderAnd(Value self, const std::function<void(HostQueryBuilder&)>& fn);
brotable::QueryPlan buildJsQueryPlan(const HostQueryBuilder& qb);
brotable::ExecOptions parseQueryExecOptions(std::span<const Value> args, size_t idx);
std::shared_ptr<const JsExprNode> unwrapJsExprOf(Value v, bool stringIsCol = true);
uint32_t lowerJsExprInto(brotable::ExprArena& arena,
                         const std::shared_ptr<const JsExprNode>& node);
bool parseJsWindowSpec(Value specVal, brotable::WindowSpec& out, std::string& err);

void attachTableExtProto(ev::ObjectBuilder& proto);
void attachSnapshotExtProto(ev::ObjectBuilder& proto);
void attachQueryExtProto(ev::ObjectBuilder& proto);
void populateTableExtNamespace(ev::ObjectBuilder& ns);

/// CSV / Parquet / Bundle IO hooks (native_table_io.cpp).
void attachTableIoExtProto(ev::ObjectBuilder& proto);
void attachSnapshotIoExtProto(ev::ObjectBuilder& proto);
void populateTableIoExtNamespace(ev::ObjectBuilder& ns);

/// Timeline, CSR Graph + Dominators, Windows & Derived columns (native_table_advanced.cpp).
void attachTableAdvancedProto(ev::ObjectBuilder& proto);
void attachSnapshotAdvancedProto(ev::ObjectBuilder& proto);
void populateTableAdvancedNamespace(ev::ObjectBuilder& ns);

/// Streaming ingest, ring-buffer, dirty packing & Arrow IPC (native_table_stream_arrow.cpp).
void attachTableStreamArrowProto(ev::ObjectBuilder& proto);
void attachSnapshotStreamArrowProto(ev::ObjectBuilder& proto);
void populateTableStreamArrowNamespace(ev::ObjectBuilder& ns);

/// KernelBuffer views, packing and read-back (native_table_kernel.cpp,
/// native_table_gpu_pack.cpp).
void attachTableKernelProto(ev::ObjectBuilder& proto);
void attachSnapshotKernelProto(ev::ObjectBuilder& proto);
void attachTableGpuPackProto(ev::ObjectBuilder& proto);
void attachSnapshotGpuPackProto(ev::ObjectBuilder& proto);
/// The thread's kernel device is up (brokernel::api::gpuDevice).
bool deviceAvailable();
/// A buffer of `bytes` on that device; null (and `err`) without one.
std::shared_ptr<brokernel::api::GpuBuffer> createDeviceBuffer(size_t bytes, std::string* err);

/// The host's extensions (addExtension), applied as each class and the
/// namespace are built (api.cpp).
void applyTableExtensions(ev::ObjectBuilder& proto);
void applySnapshotExtensions(ev::ObjectBuilder& proto);
void applyNamespaceExtensions(ev::ObjectBuilder& ns);
void applyTimelineExtensions(ev::ObjectBuilder& proto);

/// Paths (access.cpp): the host's resolver, the same for a path written
/// (its directory resolved, the file name kept), and the gate's answer.
std::string resolvePath(const std::string& src);
std::string resolveWritePath(const std::string& src);
/// Throws the access error (code EACCES, `path`) when the gate refuses.
void requirePathAccess(const std::string& path, bool write);
/// resolvePath(src), after the gate allowed reading it; throws when refused.
std::string readableAssetPath(const std::string& src);

}  // namespace brotable::api
