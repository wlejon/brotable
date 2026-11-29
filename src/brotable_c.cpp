#include "brotable/brotable_c.h"
#include "brotable/brotable.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

void copy_str(const std::string& src, char* dst, size_t cap) {
    if (dst && cap > 0) {
        size_t n = std::min(src.size(), cap - 1);
        if (n > 0) std::memcpy(dst, src.data(), n);
        dst[n] = '\0';
    }
}

brotable::ColType to_cpp_col_type(bt_col_type_t t) {
    return static_cast<brotable::ColType>(t);
}

brotable::ScalarValue to_cpp_scalar(const bt_value_t& v) {
    if (v.is_null) return brotable::ScalarValue::makeNull();
    switch (v.type) {
        case BT_COL_I32: return brotable::ScalarValue::makeI32(static_cast<int32_t>(v.i64));
        case BT_COL_U32: return brotable::ScalarValue::makeU32(static_cast<uint32_t>(v.u64));
        case BT_COL_I64: return brotable::ScalarValue::makeI64(v.i64);
        case BT_COL_F32: return brotable::ScalarValue::makeF32(static_cast<float>(v.f64));
        case BT_COL_F64: return brotable::ScalarValue::makeF64(v.f64);
        case BT_COL_BOOL: return brotable::ScalarValue::makeBool(v.i64 != 0);
        case BT_COL_DICT:
            return brotable::ScalarValue::makeDict(
                static_cast<uint32_t>(v.u64), v.str ? std::string(v.str) : std::string());
        case BT_COL_STRING:
            return brotable::ScalarValue::makeString(v.str ? std::string(v.str) : std::string());
    }
    return brotable::ScalarValue::makeNull();
}

void to_c_scalar(const brotable::ScalarValue& sv, std::string* ring, size_t ring_size,
                 size_t& cursor, bt_value_t* out) {
    out->type = static_cast<bt_col_type_t>(sv.type);
    out->is_null = sv.isNull;
    out->i64 = sv.i64;
    out->u64 = sv.u64;
    out->f64 = sv.f64;
    if (!sv.isNull && (sv.type == brotable::ColType::String || sv.type == brotable::ColType::Dict)) {
        std::string& slot = ring[cursor % ring_size];
        cursor = (cursor + 1) % ring_size;
        slot = sv.str;
        out->str = slot.c_str();
    } else {
        out->str = nullptr;
    }
}

brotable::ExecOptions to_cpp_exec_opts(const bt_exec_options_t* opts) {
    brotable::ExecOptions out;
    if (!opts) return out;
    out.useJit = opts->use_jit;
    out.useIndexes = opts->use_indexes;
    out.useParallel = opts->use_parallel;
    return out;
}

}  // namespace

struct bt_table_t {
    std::shared_ptr<brotable::Table> table;
    static constexpr size_t kStrRingSize = 32;
    mutable std::string cached_strs[kStrRingSize];
    mutable size_t cached_str_cursor = 0;
};

struct bt_snapshot_t {
    std::shared_ptr<const brotable::TableSnapshot> snap;
};

struct bt_plan_t {
    brotable::QueryPlan plan;
};

struct bt_query_result_t {
    brotable::QueryExecResult result;
    bt_table_t table_view;
};

struct bt_reactive_t {
    std::unique_ptr<brotable::ReactiveQuery> rq;
    bt_table_t table_view;
};

extern "C" {

BROTABLE_API const char* bt_version_string(void) {
    return brotable::version();
}

BROTABLE_API int bt_version_major(void) { return BROTABLE_VERSION_MAJOR; }
BROTABLE_API int bt_version_minor(void) { return BROTABLE_VERSION_MINOR; }
BROTABLE_API int bt_version_patch(void) { return BROTABLE_VERSION_PATCH; }

BROTABLE_API void bt_exec_options_init(bt_exec_options_t* opts) {
    if (!opts) return;
    opts->use_jit = true;
    opts->use_indexes = true;
    opts->use_parallel = true;
}

BROTABLE_API bt_table_t* bt_table_create(const bt_column_def_t* cols, size_t col_count) {
    try {
        std::vector<brotable::ColumnDef> defs;
        if (cols && col_count > 0) {
            defs.reserve(col_count);
            for (size_t i = 0; i < col_count; ++i) {
                defs.push_back({cols[i].name ? std::string(cols[i].name) : std::string(),
                                to_cpp_col_type(cols[i].type)});
            }
        }
        auto h = std::make_unique<bt_table_t>();
        h->table = std::make_shared<brotable::Table>(std::move(defs));
        return h.release();
    } catch (...) {
        return nullptr;
    }
}

BROTABLE_API void bt_table_destroy(bt_table_t* table) {
    delete table;
}

BROTABLE_API size_t bt_table_row_count(const bt_table_t* table) {
    return (table && table->table) ? table->table->rowCount() : 0;
}

BROTABLE_API size_t bt_table_col_count(const bt_table_t* table) {
    return (table && table->table) ? table->table->columnCount() : 0;
}

BROTABLE_API uint64_t bt_table_version(const bt_table_t* table) {
    return (table && table->table) ? table->table->version() : 0;
}

BROTABLE_API int bt_table_find_col(const bt_table_t* table, const char* name) {
    if (!table || !table->table || !name) return -1;
    try {
        return table->table->findColumn(name);
    } catch (...) {
        return -1;
    }
}

BROTABLE_API const char* bt_table_col_name(const bt_table_t* table, size_t col_idx) {
    if (!table || !table->table || col_idx >= table->table->columnCount()) return nullptr;
    return table->table->schema().columns[col_idx].name.c_str();
}

BROTABLE_API bt_col_type_t bt_table_col_type(const bt_table_t* table, size_t col_idx) {
    if (!table || !table->table || col_idx >= table->table->columnCount()) return BT_COL_I32;
    return static_cast<bt_col_type_t>(table->table->schema().columns[col_idx].type);
}

BROTABLE_API bool bt_table_append_row(bt_table_t* table, const bt_value_t* vals,
                                      size_t count, bt_row_loc_t* out_loc) {
    if (!table || !table->table) return false;
    try {
        std::vector<brotable::ScalarValue> row;
        if (vals && count > 0) {
            row.reserve(count);
            for (size_t i = 0; i < count; ++i) {
                row.push_back(to_cpp_scalar(vals[i]));
            }
        }
        brotable::RowLoc loc = table->table->appendRow(row);
        if (out_loc) {
            out_loc->chunk_idx = loc.chunkIdx;
            out_loc->row_idx = loc.rowIdx;
        }
        return true;
    } catch (...) {
        return false;
    }
}

BROTABLE_API bool bt_table_update_cell(bt_table_t* table, bt_row_loc_t loc,
                                       size_t col_idx, bt_value_t val) {
    if (!table || !table->table) return false;
    try {
        return table->table->updateCell({loc.chunk_idx, loc.row_idx}, col_idx, to_cpp_scalar(val));
    } catch (...) {
        return false;
    }
}

BROTABLE_API bool bt_table_remove_row(bt_table_t* table, bt_row_loc_t loc) {
    if (!table || !table->table) return false;
    try {
        return table->table->removeRow({loc.chunk_idx, loc.row_idx});
    } catch (...) {
        return false;
    }
}

BROTABLE_API bool bt_table_get_cell(const bt_table_t* table, bt_row_loc_t loc,
                                    size_t col_idx, bt_value_t* out) {
    if (!table || !table->table || !out) return false;
    if (col_idx >= table->table->columnCount()) return false;
    try {
        brotable::ScalarValue sv = table->table->getCell({loc.chunk_idx, loc.row_idx}, col_idx);
        to_c_scalar(sv, table->cached_strs, bt_table_t::kStrRingSize, table->cached_str_cursor, out);
        return true;
    } catch (...) {
        return false;
    }
}

BROTABLE_API bool bt_table_get_cell_at_row(const bt_table_t* table, size_t alive_ordinal,
                                           size_t col_idx, bt_value_t* out) {
    if (!table || !table->table || !out) return false;
    if (col_idx >= table->table->columnCount()) return false;
    try {
        brotable::RowLoc loc{};
        if (!table->table->resolveAliveRow(alive_ordinal, loc)) return false;
        brotable::ScalarValue sv = table->table->getCell(loc, col_idx);
        to_c_scalar(sv, table->cached_strs, bt_table_t::kStrRingSize, table->cached_str_cursor, out);
        return true;
    } catch (...) {
        return false;
    }
}

BROTABLE_API void bt_table_compact(bt_table_t* table) {
    if (!table || !table->table) return;
    try {
        table->table->compact();
    } catch (...) {
    }
}

BROTABLE_API void bt_table_clear(bt_table_t* table) {
    if (!table || !table->table) return;
    try {
        table->table->clear();
    } catch (...) {
    }
}

BROTABLE_API bool bt_table_stats(const bt_table_t* table, bt_table_stats_t* out) {
    if (!table || !table->table || !out) return false;
    try {
        auto s = table->table->stats();
        out->row_count = s.rowCount;
        out->allocated_rows = s.allocatedRows;
        out->tombstone_count = s.tombstoneCount;
        out->chunk_count = s.chunkCount;
        out->column_count = s.columnCount;
        out->fixed_bytes = s.fixedBytes;
        out->string_arena_bytes = s.stringArenaBytes;
        out->null_bitmap_bytes = s.nullBitmapBytes;
        out->dict_entries = s.dictEntries;
        out->hash_indexes = s.hashIndexes;
        out->range_indexes = s.rangeIndexes;
        out->spatial_indexes = s.spatialIndexes;
        return true;
    } catch (...) {
        return false;
    }
}

BROTABLE_API bool bt_table_create_hash_index(bt_table_t* table, const char* col_name) {
    if (!table || !table->table || !col_name) return false;
    try {
        return table->table->createIndex(std::string_view(col_name));
    } catch (...) {
        return false;
    }
}

BROTABLE_API bool bt_table_create_range_index(bt_table_t* table, const char* col_name) {
    if (!table || !table->table || !col_name) return false;
    try {
        return table->table->createRangeIndex(std::string_view(col_name));
    } catch (...) {
        return false;
    }
}

BROTABLE_API bool bt_table_create_spatial_index(bt_table_t* table, const char* name,
                                                const char* const* cols, size_t dim,
                                                double cell_size) {
    if (!table || !table->table || !name || !cols || (dim != 2 && dim != 3)) return false;
    try {
        std::vector<size_t> colIndices;
        colIndices.reserve(dim);
        for (size_t i = 0; i < dim; ++i) {
            if (!cols[i]) return false;
            int idx = table->table->findColumn(cols[i]);
            if (idx < 0) return false;
            colIndices.push_back(static_cast<size_t>(idx));
        }
        return table->table->createSpatialIndex(std::string(name), std::move(colIndices), cell_size);
    } catch (...) {
        return false;
    }
}

BROTABLE_API bt_snapshot_t* bt_table_snapshot(const bt_table_t* table) {
    if (!table || !table->table) return nullptr;
    try {
        auto s = std::make_unique<bt_snapshot_t>();
        s->snap = table->table->snapshot();
        return s.release();
    } catch (...) {
        return nullptr;
    }
}

BROTABLE_API void bt_snapshot_destroy(bt_snapshot_t* snap) {
    delete snap;
}

BROTABLE_API size_t bt_snapshot_row_count(const bt_snapshot_t* snap) {
    return (snap && snap->snap) ? snap->snap->rowCount() : 0;
}

BROTABLE_API size_t bt_snapshot_col_count(const bt_snapshot_t* snap) {
    return (snap && snap->snap) ? snap->snap->columnCount() : 0;
}

BROTABLE_API bt_plan_t* bt_plan_create(void) {
    try {
        return new bt_plan_t();
    } catch (...) {
        return nullptr;
    }
}

BROTABLE_API void bt_plan_destroy(bt_plan_t* plan) {
    delete plan;
}

BROTABLE_API uint32_t bt_plan_expr_col(bt_plan_t* plan, const char* name, uint32_t side) {
    if (!plan || !name) return BT_INVALID_EXPR;
    try {
        return plan->plan.exprs.col(std::string(name), side);
    } catch (...) {
        return BT_INVALID_EXPR;
    }
}

BROTABLE_API uint32_t bt_plan_expr_lit(bt_plan_t* plan, bt_value_t val) {
    if (!plan) return BT_INVALID_EXPR;
    try {
        return plan->plan.exprs.lit(to_cpp_scalar(val));
    } catch (...) {
        return BT_INVALID_EXPR;
    }
}

BROTABLE_API uint32_t bt_plan_expr_un(bt_plan_t* plan, bt_expr_op_t op, uint32_t a) {
    if (!plan) return BT_INVALID_EXPR;
    try {
        return plan->plan.exprs.un(static_cast<brotable::ExprOp>(op), a);
    } catch (...) {
        return BT_INVALID_EXPR;
    }
}

BROTABLE_API uint32_t bt_plan_expr_bin(bt_plan_t* plan, bt_expr_op_t op, uint32_t a, uint32_t b) {
    if (!plan) return BT_INVALID_EXPR;
    try {
        return plan->plan.exprs.bin(static_cast<brotable::ExprOp>(op), a, b);
    } catch (...) {
        return BT_INVALID_EXPR;
    }
}

BROTABLE_API uint32_t bt_plan_expr_cond(bt_plan_t* plan, uint32_t c, uint32_t t, uint32_t e) {
    if (!plan) return BT_INVALID_EXPR;
    try {
        return plan->plan.exprs.cond(c, t, e);
    } catch (...) {
        return BT_INVALID_EXPR;
    }
}

BROTABLE_API void bt_plan_add_filter(bt_plan_t* plan, uint32_t expr) {
    if (!plan || expr == BT_INVALID_EXPR) return;
    plan->plan.filters.push_back(expr);
}

BROTABLE_API void bt_plan_set_spatial_aabb(bt_plan_t* plan, const char* index_name,
                                           const double min_pt[3], const double max_pt[3]) {
    if (!plan || !index_name || !min_pt || !max_pt) return;
    plan->plan.spatialFilter.kind = brotable::SpatialFilterSpec::Kind::AABB;
    plan->plan.spatialFilter.indexName = index_name;
    for (int i = 0; i < 3; ++i) {
        plan->plan.spatialFilter.a[i] = min_pt[i];
        plan->plan.spatialFilter.b[i] = max_pt[i];
    }
}

BROTABLE_API void bt_plan_set_spatial_radius(bt_plan_t* plan, const char* index_name,
                                             const double center[3], double radius) {
    if (!plan || !index_name || !center) return;
    plan->plan.spatialFilter.kind = brotable::SpatialFilterSpec::Kind::Radius;
    plan->plan.spatialFilter.indexName = index_name;
    for (int i = 0; i < 3; ++i) plan->plan.spatialFilter.a[i] = center[i];
    plan->plan.spatialFilter.radius = radius;
}

BROTABLE_API void bt_plan_set_join(bt_plan_t* plan, bt_join_kind_t kind,
                                   const bt_snapshot_t* right,
                                   const char* const* left_keys,
                                   const char* const* right_keys,
                                   size_t key_count) {
    if (!plan) return;
    plan->plan.join.kind = static_cast<brotable::JoinSpec::Kind>(kind);
    plan->plan.join.rightTable = right ? right->snap : nullptr;
    plan->plan.join.leftKeys.clear();
    plan->plan.join.rightKeys.clear();
    for (size_t i = 0; i < key_count; ++i) {
        if (left_keys && left_keys[i]) plan->plan.join.leftKeys.emplace_back(left_keys[i]);
        if (right_keys && right_keys[i]) plan->plan.join.rightKeys.emplace_back(right_keys[i]);
    }
}

BROTABLE_API void bt_plan_add_group_key(bt_plan_t* plan, uint32_t expr, const char* alias) {
    if (!plan || expr == BT_INVALID_EXPR) return;
    plan->plan.groupKeys.push_back(expr);
    plan->plan.groupAliases.emplace_back(alias ? alias : "");
}

BROTABLE_API void bt_plan_add_agg(bt_plan_t* plan, bt_agg_kind_t kind,
                                  uint32_t expr, const char* alias) {
    if (!plan) return;
    brotable::AggSpec agg;
    agg.kind = static_cast<brotable::AggSpec::Kind>(kind);
    agg.expr = expr;
    agg.alias = alias ? alias : "";
    plan->plan.aggregates.push_back(std::move(agg));
}

BROTABLE_API void bt_plan_add_select(bt_plan_t* plan, uint32_t expr, const char* alias) {
    if (!plan || expr == BT_INVALID_EXPR) return;
    brotable::SelectItem item;
    item.expr = expr;
    item.alias = alias ? alias : "";
    plan->plan.selectItems.push_back(std::move(item));
}

BROTABLE_API void bt_plan_add_order_by(bt_plan_t* plan, uint32_t expr, bool descending) {
    if (!plan || expr == BT_INVALID_EXPR) return;
    brotable::OrderByItem ob;
    ob.expr = expr;
    ob.descending = descending;
    plan->plan.orderBy.push_back(ob);
}

BROTABLE_API void bt_plan_set_limit(bt_plan_t* plan, int64_t limit, int64_t offset) {
    if (!plan) return;
    plan->plan.limit = limit;
    plan->plan.offset = offset;
}

BROTABLE_API bt_query_result_t* bt_query_execute(const bt_snapshot_t* snap,
                                                 const bt_plan_t* plan,
                                                 const bt_exec_options_t* opts) {
    if (!snap || !snap->snap || !plan) return nullptr;
    try {
        auto out = std::make_unique<bt_query_result_t>();
        out->result = brotable::executeQuery(*snap->snap, plan->plan, to_cpp_exec_opts(opts));
        out->table_view.table = out->result.table;
        return out.release();
    } catch (const std::exception& e) {
        try {
            auto out = std::make_unique<bt_query_result_t>();
            out->result.ok = false;
            out->result.error = e.what();
            return out.release();
        } catch (...) {
            return nullptr;
        }
    } catch (...) {
        return nullptr;
    }
}

BROTABLE_API void bt_query_result_destroy(bt_query_result_t* res) {
    delete res;
}

BROTABLE_API bool bt_query_result_ok(const bt_query_result_t* res) {
    return res ? res->result.ok : false;
}

BROTABLE_API const char* bt_query_result_error(const bt_query_result_t* res) {
    return res ? res->result.error.c_str() : "null result";
}

BROTABLE_API const bt_table_t* bt_query_result_table(const bt_query_result_t* res) {
    if (!res || !res->table_view.table) return nullptr;
    return &res->table_view;
}

BROTABLE_API bool bt_query_result_used_jit(const bt_query_result_t* res) {
    return res ? res->result.usedJit : false;
}

BROTABLE_API bool bt_query_result_used_simd(const bt_query_result_t* res) {
    return res ? res->result.usedSimd : false;
}

BROTABLE_API bool bt_query_result_used_index(const bt_query_result_t* res) {
    return res ? (res->result.usedIndex || res->result.usedRangeIndex || res->result.usedSpatialIndex) : false;
}

BROTABLE_API bool bt_query_explain(const bt_snapshot_t* snap, const bt_plan_t* plan,
                                   const bt_exec_options_t* opts,
                                   char* strategy_buf, size_t strategy_cap,
                                   char* err_buf, size_t err_cap) {
    if (!snap || !snap->snap || !plan) {
        copy_str("invalid argument", err_buf, err_cap);
        return false;
    }
    try {
        auto ex = brotable::explainQuery(*snap->snap, plan->plan, to_cpp_exec_opts(opts));
        copy_str(ex.strategy, strategy_buf, strategy_cap);
        copy_str(ex.error, err_buf, err_cap);
        return ex.ok;
    } catch (const std::exception& e) {
        copy_str(e.what(), err_buf, err_cap);
        return false;
    } catch (...) {
        copy_str("unknown exception in explainQuery", err_buf, err_cap);
        return false;
    }
}

BROTABLE_API bt_reactive_t* bt_reactive_create(bt_table_t* table, const bt_plan_t* plan,
                                               const bt_exec_options_t* opts) {
    if (!table || !table->table || !plan) return nullptr;
    try {
        auto h = std::make_unique<bt_reactive_t>();
        h->rq = std::make_unique<brotable::ReactiveQuery>(
            table->table, plan->plan, to_cpp_exec_opts(opts));
        return h.release();
    } catch (...) {
        return nullptr;
    }
}

BROTABLE_API void bt_reactive_destroy(bt_reactive_t* rq) {
    delete rq;
}

BROTABLE_API bool bt_reactive_is_dirty(const bt_reactive_t* rq) {
    return (rq && rq->rq) ? rq->rq->isDirty() : false;
}

BROTABLE_API const bt_table_t* bt_reactive_refresh(bt_reactive_t* rq,
                                                   bt_refresh_stats_t* out_stats) {
    if (!rq || !rq->rq) return nullptr;
    try {
        auto r = rq->rq->refresh();
        rq->table_view.table = r.table;
        if (out_stats) {
            out_stats->changed = r.changed;
            out_stats->version = r.version;
            out_stats->recomputed_chunks = r.recomputedChunks;
            out_stats->reused_chunks = r.reusedChunks;
            out_stats->used_incremental_agg = r.usedIncrementalAgg;
            out_stats->used_incremental_join = r.usedIncrementalJoin;
        }
        return rq->table_view.table ? &rq->table_view : nullptr;
    } catch (...) {
        return nullptr;
    }
}

BROTABLE_API bt_table_t* bt_ingest_csv_memory(const char* data, size_t size,
                                              char* err_buf, size_t err_cap) {
    try {
        std::string err;
        auto tbl = brotable::ingestCsvFromMemory(data, size, brotable::CsvIngestOptions{}, &err);
        copy_str(err, err_buf, err_cap);
        if (!tbl) return nullptr;
        auto h = std::make_unique<bt_table_t>();
        h->table = std::move(tbl);
        return h.release();
    } catch (const std::exception& e) {
        copy_str(e.what(), err_buf, err_cap);
        return nullptr;
    } catch (...) {
        copy_str("unknown CSV ingest error", err_buf, err_cap);
        return nullptr;
    }
}

BROTABLE_API bt_table_t* bt_ingest_csv_file(const char* path,
                                            char* err_buf, size_t err_cap) {
    if (!path) {
        copy_str("null path", err_buf, err_cap);
        return nullptr;
    }
    try {
        std::string err;
        auto tbl = brotable::ingestCsvFromFile(std::string(path), brotable::CsvIngestOptions{}, &err);
        copy_str(err, err_buf, err_cap);
        if (!tbl) return nullptr;
        auto h = std::make_unique<bt_table_t>();
        h->table = std::move(tbl);
        return h.release();
    } catch (const std::exception& e) {
        copy_str(e.what(), err_buf, err_cap);
        return nullptr;
    } catch (...) {
        copy_str("unknown CSV file ingest error", err_buf, err_cap);
        return nullptr;
    }
}

BROTABLE_API bt_table_t* bt_ingest_parquet_file(const char* path,
                                                char* err_buf, size_t err_cap) {
    if (!path) {
        copy_str("null path", err_buf, err_cap);
        return nullptr;
    }
    try {
        std::string err;
        auto tbl = brotable::ingestParquetFromFile(std::string(path), brotable::ParquetIngestOptions{}, &err);
        copy_str(err, err_buf, err_cap);
        if (!tbl) return nullptr;
        auto h = std::make_unique<bt_table_t>();
        h->table = std::move(tbl);
        return h.release();
    } catch (const std::exception& e) {
        copy_str(e.what(), err_buf, err_cap);
        return nullptr;
    } catch (...) {
        copy_str("unknown Parquet ingest error", err_buf, err_cap);
        return nullptr;
    }
}

BROTABLE_API bool bt_save_parquet_file(const bt_snapshot_t* snap, const char* path,
                                       bool compress_lz4, char* err_buf, size_t err_cap) {
    if (!snap || !snap->snap || !path) {
        copy_str("invalid argument", err_buf, err_cap);
        return false;
    }
    try {
        std::string err;
        brotable::ParquetSaveOptions opts;
        opts.compressLz4 = compress_lz4;
        bool ok = brotable::saveSnapshotToParquetFile(*snap->snap, std::string(path), opts, &err);
        copy_str(err, err_buf, err_cap);
        return ok;
    } catch (const std::exception& e) {
        copy_str(e.what(), err_buf, err_cap);
        return false;
    } catch (...) {
        copy_str("unknown Parquet save error", err_buf, err_cap);
        return false;
    }
}

BROTABLE_API bool bt_save_file(const bt_snapshot_t* snap, const char* path,
                               bool compress_lz4, char* err_buf, size_t err_cap) {
    if (!snap || !snap->snap || !path) {
        copy_str("invalid argument", err_buf, err_cap);
        return false;
    }
    try {
        std::string err;
        brotable::SaveOptions opts;
        opts.compress = compress_lz4;
        bool ok = brotable::saveSnapshotToFile(*snap->snap, std::string(path), opts, &err);
        copy_str(err, err_buf, err_cap);
        return ok;
    } catch (const std::exception& e) {
        copy_str(e.what(), err_buf, err_cap);
        return false;
    } catch (...) {
        copy_str("unknown brotable save error", err_buf, err_cap);
        return false;
    }
}

BROTABLE_API bt_table_t* bt_load_file(const char* path, char* err_buf, size_t err_cap) {
    if (!path) {
        copy_str("null path", err_buf, err_cap);
        return nullptr;
    }
    try {
        std::string err;
        auto tbl = brotable::loadTableFromFile(std::string(path), &err);
        copy_str(err, err_buf, err_cap);
        if (!tbl) return nullptr;
        auto h = std::make_unique<bt_table_t>();
        h->table = std::move(tbl);
        return h.release();
    } catch (const std::exception& e) {
        copy_str(e.what(), err_buf, err_cap);
        return nullptr;
    } catch (...) {
        copy_str("unknown brotable load error", err_buf, err_cap);
        return nullptr;
    }
}

BROTABLE_API bt_snapshot_t* bt_mmap_file(const char* path, bool verify_checksum,
                                         char* err_buf, size_t err_cap) {
    if (!path) {
        copy_str("null path", err_buf, err_cap);
        return nullptr;
    }
    try {
        std::string err;
        auto snap = brotable::mmapSnapshotFromFile(std::string(path), &err, verify_checksum);
        copy_str(err, err_buf, err_cap);
        if (!snap) return nullptr;
        auto h = std::make_unique<bt_snapshot_t>();
        h->snap = std::move(snap);
        return h.release();
    } catch (const std::exception& e) {
        copy_str(e.what(), err_buf, err_cap);
        return nullptr;
    } catch (...) {
        copy_str("unknown brotable mmap error", err_buf, err_cap);
        return nullptr;
    }
}

}  // extern "C"
