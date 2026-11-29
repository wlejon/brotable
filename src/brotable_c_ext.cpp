#include "brotable_c_internal.h"

#include <cstring>
#include <memory>
#include <string>
#include <vector>

using brotable::capi::copy_str;
using brotable::capi::to_cpp_col_type;
using brotable::capi::to_cpp_scalar;

namespace {

struct ExternalReleaseGuard {
    void (*fn)(void*);
    void* ud;
    ~ExternalReleaseGuard() {
        if (fn) fn(ud);
    }
};

brotable::WindowSpec to_cpp_window_spec(const bt_window_spec_t& in) {
    brotable::WindowSpec out;
    out.op = static_cast<brotable::WindowOp>(in.op);
    if (in.alias) out.alias = in.alias;
    if (in.input_col) out.inputCol = in.input_col;
    if (in.partition_by && in.partition_count > 0) {
        out.partitionBy.reserve(in.partition_count);
        for (size_t i = 0; i < in.partition_count; ++i) {
            if (in.partition_by[i]) out.partitionBy.emplace_back(in.partition_by[i]);
        }
    }
    if (in.order_cols && in.order_count > 0) {
        out.orderBy.reserve(in.order_count);
        for (size_t i = 0; i < in.order_count; ++i) {
            if (in.order_cols[i]) {
                out.orderBy.push_back(brotable::WindowOrderKey{
                    in.order_cols[i],
                    in.order_desc ? in.order_desc[i] : false,
                });
            }
        }
    }
    out.offset = in.offset;
    out.framePreceding = in.frame_preceding;
    out.frameFollowing = in.frame_following;
    out.defaultValue = to_cpp_scalar(in.default_value);
    return out;
}

brotable::PackSpec to_cpp_pack_spec(const bt_pack_spec_t& in) {
    brotable::PackSpec out;
    out.layout = static_cast<brotable::PackLayout>(in.layout);
    out.aosStrideBytes = in.aos_stride_bytes;
    if (in.fields && in.field_count > 0) {
        out.fields.reserve(in.field_count);
        for (size_t i = 0; i < in.field_count; ++i) {
            const auto& f = in.fields[i];
            brotable::PackField pf;
            if (f.col_name) pf.colName = f.col_name;
            pf.colIdx = f.col_idx;
            pf.dtype = static_cast<brotable::PackDtype>(f.dtype);
            pf.scale = f.scale == 0.0 ? 1.0 : f.scale;
            pf.bias = f.bias;
            pf.byteOffset = f.byte_offset;
            out.fields.push_back(std::move(pf));
        }
    }
    return out;
}

bt_pack_result_t to_c_pack_result(const brotable::PackResult& r, char* err_buf, size_t err_cap) {
    if (!r.ok) copy_str(r.error, err_buf, err_cap);
    bt_pack_result_t out{};
    out.ok = r.ok;
    out.rows_packed = r.rowsPacked;
    out.bytes_written = r.bytesWritten;
    out.stride_bytes = r.strideBytes;
    out.chunks_touched = r.chunksTouched;
    return out;
}

bt_table_t* wrap_table(std::shared_ptr<brotable::Table> tbl) {
    if (!tbl) return nullptr;
    auto* wrap = new bt_table_t();
    wrap->table = std::move(tbl);
    return wrap;
}

}  // namespace

struct bt_timeline_t {
    std::shared_ptr<brotable::TableTimeline> tl;
};

struct bt_graph_t {
    std::shared_ptr<brotable::GraphIndex> graph;
};

struct bt_stream_t {
    std::unique_ptr<brotable::StreamIngestor> stream;
};

extern "C" {

/* ── Zero-Copy Chunks & Eviction ─────────────────────────────────────────── */

BROTABLE_API bool bt_table_append_zero_copy_chunk(bt_table_t* t,
                                                  uint32_t row_count,
                                                  const bt_zero_copy_col_t* cols,
                                                  size_t col_count,
                                                  char* err_buf, size_t err_cap) {
    if (!t || !t->table || !cols) {
        copy_str("invalid table or columns", err_buf, err_cap);
        return false;
    }
    std::vector<brotable::Table::ZeroCopyColumnRef> refs(col_count);
    for (size_t c = 0; c < col_count; ++c) {
        refs[c].fixedData = cols[c].fixed_data;
        refs[c].fixedBytes = cols[c].fixed_bytes;
        refs[c].strArena = cols[c].str_arena;
        refs[c].strArenaBytes = cols[c].str_arena_bytes;
        refs[c].nullWords = cols[c].null_words;
        if (cols[c].release) {
            refs[c].owner = std::make_shared<ExternalReleaseGuard>(
                ExternalReleaseGuard{cols[c].release, cols[c].user_data});
        } else {
            static const int kStaticOwnerSentinel = 1;
            refs[c].owner = std::shared_ptr<const void>(&kStaticOwnerSentinel, [](const void*) {});
        }
    }
    std::string err;
    const bool ok = t->table->appendZeroCopyChunk(row_count, refs, &err);
    if (!ok) copy_str(err, err_buf, err_cap);
    return ok;
}

BROTABLE_API size_t bt_table_evict_oldest_chunks(bt_table_t* t, size_t count) {
    return (t && t->table) ? t->table->evictOldestChunks(count) : 0;
}

BROTABLE_API bool bt_table_restore_row(bt_table_t* t, bt_row_loc_t loc,
                                       const bt_value_t* values, size_t value_count) {
    if (!t || !t->table || (!values && value_count > 0)) return false;
    std::vector<brotable::ScalarValue> cpp_vals;
    cpp_vals.reserve(value_count);
    for (size_t i = 0; i < value_count; ++i) {
        cpp_vals.push_back(to_cpp_scalar(values[i]));
    }
    return t->table->restoreRow(brotable::RowLoc{loc.chunk_idx, loc.row_idx}, cpp_vals);
}

/* ── Timeline ────────────────────────────────────────────────────────────── */

BROTABLE_API bt_timeline_t* bt_timeline_create(bt_table_t* table,
                                               const bt_timeline_options_t* opts) {
    if (!table || !table->table) return nullptr;
    brotable::TimelineOptions cpp_opts;
    if (opts) {
        if (opts->keyframe_interval > 0) cpp_opts.keyframeInterval = opts->keyframe_interval;
        cpp_opts.maxTicks = opts->max_ticks;
    }
    auto* wrap = new bt_timeline_t();
    wrap->tl = std::make_shared<brotable::TableTimeline>(table->table, cpp_opts);
    return wrap;
}

BROTABLE_API void bt_timeline_destroy(bt_timeline_t* tl) {
    delete tl;
}

BROTABLE_API bt_row_loc_t bt_timeline_append_row(bt_timeline_t* tl,
                                                 const bt_value_t* values,
                                                 size_t value_count) {
    bt_row_loc_t invalid{UINT32_MAX, UINT32_MAX};
    if (!tl || !tl->tl || (!values && value_count > 0)) return invalid;
    std::vector<brotable::ScalarValue> cpp_vals;
    cpp_vals.reserve(value_count);
    for (size_t i = 0; i < value_count; ++i) {
        cpp_vals.push_back(to_cpp_scalar(values[i]));
    }
    auto loc = tl->tl->appendRow(cpp_vals);
    return bt_row_loc_t{loc.chunkIdx, loc.rowIdx};
}

BROTABLE_API bool bt_timeline_update_cell(bt_timeline_t* tl, bt_row_loc_t loc,
                                          size_t col_idx, bt_value_t value) {
    if (!tl || !tl->tl) return false;
    return tl->tl->updateCell(brotable::RowLoc{loc.chunk_idx, loc.row_idx}, col_idx,
                              to_cpp_scalar(value));
}

BROTABLE_API bool bt_timeline_remove_row(bt_timeline_t* tl, bt_row_loc_t loc) {
    if (!tl || !tl->tl) return false;
    return tl->tl->removeRow(brotable::RowLoc{loc.chunk_idx, loc.row_idx});
}

BROTABLE_API bool bt_timeline_commit(bt_timeline_t* tl, int64_t tick, const char* tag) {
    if (!tl || !tl->tl) return false;
    return tl->tl->commit(tick, tag ? std::string(tag) : std::string());
}

BROTABLE_API bool bt_timeline_commit_snapshot(bt_timeline_t* tl, int64_t tick, const char* tag) {
    if (!tl || !tl->tl) return false;
    return tl->tl->commitSnapshot(tick, tag ? std::string(tag) : std::string());
}

BROTABLE_API size_t bt_timeline_tick_count(const bt_timeline_t* tl) {
    return (tl && tl->tl) ? tl->tl->tickCount() : 0;
}

BROTABLE_API int64_t bt_timeline_min_tick(const bt_timeline_t* tl) {
    return (tl && tl->tl) ? tl->tl->minTick() : 0;
}

BROTABLE_API int64_t bt_timeline_max_tick(const bt_timeline_t* tl) {
    return (tl && tl->tl) ? tl->tl->maxTick() : 0;
}

BROTABLE_API bt_snapshot_t* bt_timeline_snapshot_at(bt_timeline_t* tl, int64_t tick) {
    if (!tl || !tl->tl) return nullptr;
    auto snap = tl->tl->snapshotAt(tick);
    if (!snap) return nullptr;
    auto* wrap = new bt_snapshot_t();
    wrap->snap = std::move(snap);
    return wrap;
}

BROTABLE_API bt_table_t* bt_timeline_materialize_at(bt_timeline_t* tl, int64_t tick) {
    if (!tl || !tl->tl) return nullptr;
    return wrap_table(tl->tl->materializeAt(tick));
}

BROTABLE_API bool bt_timeline_save_file(const bt_timeline_t* tl, const char* path,
                                        char* err_buf, size_t err_cap) {
    if (!tl || !tl->tl || !path) {
        copy_str("invalid timeline or path", err_buf, err_cap);
        return false;
    }
    std::string err;
    if (!tl->tl->saveToFile(path, &err)) {
        copy_str(err, err_buf, err_cap);
        return false;
    }
    return true;
}

BROTABLE_API bt_timeline_t* bt_timeline_load_file(const char* path,
                                                  char* err_buf, size_t err_cap) {
    if (!path) {
        copy_str("null path", err_buf, err_cap);
        return nullptr;
    }
    std::string err;
    auto loaded = brotable::TableTimeline::loadFromFile(path, &err);
    if (!loaded) {
        copy_str(err, err_buf, err_cap);
        return nullptr;
    }
    auto* wrap = new bt_timeline_t();
    wrap->tl = std::move(loaded);
    return wrap;
}

/* ── Graph & Dominators ──────────────────────────────────────────────────── */

BROTABLE_API void bt_graph_options_init(bt_graph_options_t* opts) {
    if (!opts) return;
    opts->src_col = "src";
    opts->dst_col = "dst";
    opts->weight_col = nullptr;
    opts->directed = true;
    opts->build_reverse = true;
}

BROTABLE_API bt_graph_t* bt_graph_create(const bt_snapshot_t* edge_snap,
                                         const bt_graph_options_t* opts,
                                         char* err_buf, size_t err_cap) {
    if (!edge_snap || !edge_snap->snap) {
        copy_str("null snapshot", err_buf, err_cap);
        return nullptr;
    }
    brotable::GraphOptions cpp_opts;
    if (opts) {
        if (opts->src_col) cpp_opts.srcCol = opts->src_col;
        if (opts->dst_col) cpp_opts.dstCol = opts->dst_col;
        if (opts->weight_col) cpp_opts.weightCol = opts->weight_col;
        cpp_opts.directed = opts->directed;
        cpp_opts.buildReverse = opts->build_reverse;
    }
    std::string err;
    auto g = brotable::GraphIndex::build(*edge_snap->snap, cpp_opts, &err);
    if (!g) {
        copy_str(err, err_buf, err_cap);
        return nullptr;
    }
    auto* wrap = new bt_graph_t();
    wrap->graph = std::move(g);
    return wrap;
}

BROTABLE_API void bt_graph_destroy(bt_graph_t* g) {
    delete g;
}

BROTABLE_API bool bt_graph_refresh(bt_graph_t* g, const bt_snapshot_t* edge_snap,
                                   char* err_buf, size_t err_cap) {
    if (!g || !g->graph || !edge_snap || !edge_snap->snap) {
        copy_str("invalid graph or snapshot", err_buf, err_cap);
        return false;
    }
    std::string err;
    if (!g->graph->refreshIfNeeded(*edge_snap->snap, &err)) {
        copy_str(err, err_buf, err_cap);
        return false;
    }
    return true;
}

BROTABLE_API size_t bt_graph_node_count(const bt_graph_t* g) {
    return (g && g->graph) ? g->graph->nodeCount() : 0;
}

BROTABLE_API size_t bt_graph_edge_count(const bt_graph_t* g) {
    return (g && g->graph) ? g->graph->edgeCount() : 0;
}

BROTABLE_API uint32_t bt_graph_degree_out(const bt_graph_t* g, int64_t node_id) {
    return (g && g->graph) ? g->graph->degreeOut(node_id) : 0;
}

BROTABLE_API uint32_t bt_graph_degree_in(const bt_graph_t* g, int64_t node_id) {
    return (g && g->graph) ? g->graph->degreeIn(node_id) : 0;
}

BROTABLE_API bt_table_t* bt_graph_bfs(const bt_graph_t* g, const int64_t* roots,
                                      size_t root_count, uint32_t max_depth, bool reverse) {
    if (!g || !g->graph || (!roots && root_count > 0)) return nullptr;
    std::span<const int64_t> span(roots, root_count);
    auto res = g->graph->bfs(span, max_depth, reverse);
    return wrap_table(res.toTable());
}

BROTABLE_API bool bt_graph_shortest_path(const bt_graph_t* g, int64_t src, int64_t dst,
                                         bool weighted, int64_t* out_nodes,
                                         size_t max_nodes, size_t* out_len,
                                         double* out_total_weight) {
    if (!g || !g->graph) return false;
    auto res = g->graph->shortestPath(src, dst, weighted);
    if (!res.found) {
        if (out_len) *out_len = 0;
        if (out_total_weight) *out_total_weight = 0.0;
        return false;
    }
    if (out_len) *out_len = res.nodes.size();
    if (out_total_weight) *out_total_weight = res.totalWeight;
    if (out_nodes && max_nodes > 0) {
        const size_t n = std::min(max_nodes, res.nodes.size());
        std::memcpy(out_nodes, res.nodes.data(), n * sizeof(int64_t));
    }
    return true;
}

BROTABLE_API bt_table_t* bt_graph_connected_components(const bt_graph_t* g,
                                                       bool weakly_connected) {
    if (!g || !g->graph) return nullptr;
    return wrap_table(g->graph->connectedComponents(weakly_connected).toTable());
}

BROTABLE_API bt_table_t* bt_graph_dominators(const bt_graph_t* g, int64_t root,
                                             const bt_snapshot_t* node_snap,
                                             const char* node_id_col,
                                             const char* self_weight_col) {
    if (!g || !g->graph) return nullptr;
    const brotable::TableSnapshot* ns = (node_snap && node_snap->snap) ? node_snap->snap.get() : nullptr;
    std::string_view id_col = node_id_col ? node_id_col : "id";
    std::string_view wt_col = self_weight_col ? self_weight_col : "";
    return wrap_table(g->graph->dominators(root, ns, id_col, wt_col).toTable());
}

BROTABLE_API bool bt_graph_topological_sort(const bt_graph_t* g, int64_t* out_order,
                                            size_t max_nodes, size_t* out_len,
                                            bool* out_has_cycle) {
    if (!g || !g->graph) return false;
    auto res = g->graph->topologicalSort();
    if (out_has_cycle) *out_has_cycle = res.hasCycle;
    if (out_len) *out_len = res.order.size();
    if (out_order && max_nodes > 0 && !res.order.empty()) {
        const size_t n = std::min(max_nodes, res.order.size());
        std::memcpy(out_order, res.order.data(), n * sizeof(int64_t));
    }
    return !res.hasCycle;
}

/* ── Window Functions & Derived Columns ──────────────────────────────────── */

BROTABLE_API void bt_plan_add_window(bt_plan_t* plan, const bt_window_spec_t* spec) {
    if (!plan || !spec) return;
    plan->plan.windows.push_back(to_cpp_window_spec(*spec));
}

BROTABLE_API bt_table_t* bt_window_evaluate(const bt_snapshot_t* snap,
                                            const bt_window_spec_t* specs,
                                            size_t spec_count,
                                            char* err_buf, size_t err_cap) {
    if (!snap || !snap->snap) {
        copy_str("null snapshot", err_buf, err_cap);
        return nullptr;
    }
    std::vector<brotable::WindowSpec> cpp_specs;
    cpp_specs.reserve(spec_count);
    for (size_t i = 0; i < spec_count; ++i) {
        cpp_specs.push_back(to_cpp_window_spec(specs[i]));
    }
    std::string err;
    auto res = brotable::evaluateWindows(*snap->snap, cpp_specs, &err);
    if (!res) copy_str(err, err_buf, err_cap);
    return wrap_table(std::move(res));
}

BROTABLE_API bt_table_t* bt_materialize_derived(const bt_snapshot_t* snap,
                                                const bt_plan_t* expr_holder,
                                                const bt_derived_spec_t* specs,
                                                size_t spec_count,
                                                bool use_jit,
                                                char* err_buf, size_t err_cap) {
    if (!snap || !snap->snap || !expr_holder || (!specs && spec_count > 0)) {
        copy_str("invalid derived column arguments", err_buf, err_cap);
        return nullptr;
    }
    std::vector<brotable::DerivedColumnSpec> cpp_specs(spec_count);
    for (size_t i = 0; i < spec_count; ++i) {
        cpp_specs[i].name = specs[i].name ? specs[i].name : ("col_" + std::to_string(i));
        cpp_specs[i].outputType = to_cpp_col_type(specs[i].output_type);
        cpp_specs[i].exprs = expr_holder->plan.exprs;
        cpp_specs[i].rootExpr = specs[i].root_expr;
    }
    std::string err;
    auto res = brotable::materializeDerivedColumns(*snap->snap, cpp_specs, use_jit, &err);
    if (!res) copy_str(err, err_buf, err_cap);
    return wrap_table(std::move(res));
}

/* ── Streaming & Packing ─────────────────────────────────────────────────── */

BROTABLE_API bt_stream_t* bt_stream_create(const bt_column_def_t* cols, size_t col_count,
                                           const bt_stream_options_t* opts) {
    brotable::Schema schema;
    if (cols && col_count > 0) {
        for (size_t i = 0; i < col_count; ++i) {
            schema.addColumn(cols[i].name ? cols[i].name : ("col_" + std::to_string(i)),
                             to_cpp_col_type(cols[i].type));
        }
    }
    brotable::StreamOptions cpp_opts;
    if (opts) {
        cpp_opts.maxChunks = opts->max_chunks;
        if (opts->max_pending_chunks > 0) cpp_opts.maxPendingChunks = opts->max_pending_chunks;
        cpp_opts.dropOnOverflow = opts->drop_on_overflow;
    }
    auto* wrap = new bt_stream_t();
    wrap->stream = std::make_unique<brotable::StreamIngestor>(std::move(schema), cpp_opts);
    return wrap;
}

BROTABLE_API void bt_stream_destroy(bt_stream_t* st) {
    delete st;
}

BROTABLE_API bool bt_stream_push_row(bt_stream_t* st, const bt_value_t* values,
                                     size_t value_count) {
    if (!st || !st->stream || (!values && value_count > 0)) return false;
    std::vector<brotable::ScalarValue> cpp_vals;
    cpp_vals.reserve(value_count);
    for (size_t i = 0; i < value_count; ++i) {
        cpp_vals.push_back(to_cpp_scalar(values[i]));
    }
    return st->stream->pushRow(cpp_vals);
}

BROTABLE_API size_t bt_stream_push_typed_batch(bt_stream_t* st, uint32_t count,
                                               const void* const* col_data) {
    if (!st || !st->stream) return 0;
    return st->stream->pushTypedBatch(count, col_data);
}

BROTABLE_API void bt_stream_flush(bt_stream_t* st) {
    if (st && st->stream) st->stream->flush();
}

BROTABLE_API size_t bt_stream_drain(bt_stream_t* st, bt_table_t* target) {
    if (!st || !st->stream || !target || !target->table) return 0;
    return st->stream->drain(*target->table);
}

BROTABLE_API bt_snapshot_t* bt_stream_drain_snapshot(bt_stream_t* st, bt_table_t* target) {
    if (!st || !st->stream || !target || !target->table) return nullptr;
    auto snap = st->stream->drainAndSnapshot(*target->table);
    if (!snap) return nullptr;
    auto* wrap = new bt_snapshot_t();
    wrap->snap = std::move(snap);
    return wrap;
}

BROTABLE_API bt_stream_stats_t bt_stream_stats(const bt_stream_t* st) {
    bt_stream_stats_t out{};
    if (!st || !st->stream) return out;
    auto s = st->stream->stats();
    out.rows_pushed = s.rowsPushed;
    out.rows_published = s.rowsPublished;
    out.chunks_published = s.chunksPublished;
    out.chunks_evicted = s.chunksEvicted;
    out.dropped_rows = s.droppedRows;
    out.pending_chunks = s.pendingChunks;
    return out;
}

BROTABLE_API void bt_pack_field_init(bt_pack_field_t* f, const char* col_name,
                                     bt_pack_dtype_t dtype) {
    if (!f) return;
    f->col_name = col_name;
    f->col_idx = -1;
    f->dtype = dtype;
    f->scale = 1.0;
    f->bias = 0.0;
    f->byte_offset = UINT32_MAX;
}

BROTABLE_API size_t bt_pack_compute_bytes(const bt_pack_spec_t* spec, size_t row_count,
                                          size_t* out_stride) {
    if (!spec) return 0;
    return brotable::computePackedBytes(to_cpp_pack_spec(*spec), row_count, out_stride);
}

BROTABLE_API bt_pack_result_t bt_pack_snapshot_into(const bt_snapshot_t* snap,
                                                    const bt_pack_spec_t* spec,
                                                    void* dst, size_t dst_bytes,
                                                    char* err_buf, size_t err_cap) {
    if (!snap || !snap->snap || !spec) {
        copy_str("null snapshot or pack spec", err_buf, err_cap);
        return bt_pack_result_t{};
    }
    return to_c_pack_result(
        brotable::packSnapshotInto(*snap->snap, to_cpp_pack_spec(*spec), dst, dst_bytes),
        err_buf, err_cap);
}

BROTABLE_API bt_pack_result_t bt_pack_dirty_chunks_into(const bt_snapshot_t* snap,
                                                        uint64_t since_version,
                                                        const bt_pack_spec_t* spec,
                                                        void* dst, size_t dst_bytes,
                                                        char* err_buf, size_t err_cap) {
    if (!snap || !snap->snap || !spec) {
        copy_str("null snapshot or pack spec", err_buf, err_cap);
        return bt_pack_result_t{};
    }
    return to_c_pack_result(
        brotable::packDirtyChunksInto(*snap->snap, since_version,
                                      to_cpp_pack_spec(*spec), dst, dst_bytes),
        err_buf, err_cap);
}

/* ── Apache Arrow C Data & Stream Interop ────────────────────────────────── */

BROTABLE_API bool bt_export_chunk_arrow(const bt_snapshot_t* snap, size_t chunk_idx,
                                        struct ArrowSchema* out_schema,
                                        struct ArrowArray* out_array,
                                        char* err_buf, size_t err_cap) {
    if (!snap || !snap->snap) {
        copy_str("null snapshot", err_buf, err_cap);
        return false;
    }
    std::string err;
    const bool ok = brotable::exportChunkToArrow(*snap->snap, chunk_idx, out_schema, out_array, &err);
    if (!ok) copy_str(err, err_buf, err_cap);
    return ok;
}

BROTABLE_API bool bt_export_snapshot_arrow_stream(const bt_snapshot_t* snap,
                                                  struct ArrowArrayStream* out_stream,
                                                  char* err_buf, size_t err_cap) {
    if (!snap || !snap->snap) {
        copy_str("null snapshot", err_buf, err_cap);
        return false;
    }
    std::string err;
    const bool ok = brotable::exportSnapshotToArrowStream(snap->snap, out_stream, &err);
    if (!ok) copy_str(err, err_buf, err_cap);
    return ok;
}

BROTABLE_API bool bt_import_arrow(bt_table_t* t,
                                  const struct ArrowSchema* schema,
                                  const struct ArrowArray* array,
                                  char* err_buf, size_t err_cap) {
    if (!t || !t->table) {
        copy_str("null table", err_buf, err_cap);
        return false;
    }
    std::string err;
    const bool ok = brotable::importFromArrow(*t->table, schema, array, &err);
    if (!ok) copy_str(err, err_buf, err_cap);
    return ok;
}

BROTABLE_API bool bt_import_arrow_stream(bt_table_t* t,
                                         struct ArrowArrayStream* stream,
                                         char* err_buf, size_t err_cap) {
    if (!t || !t->table) {
        copy_str("null table", err_buf, err_cap);
        return false;
    }
    std::string err;
    const bool ok = brotable::importFromArrowStream(*t->table, stream, &err);
    if (!ok) copy_str(err, err_buf, err_cap);
    return ok;
}

BROTABLE_API bt_table_t* bt_table_from_arrow_stream(struct ArrowArrayStream* stream,
                                                    char* err_buf, size_t err_cap) {
    std::string err;
    auto tbl = brotable::tableFromArrowStream(stream, &err);
    if (!tbl) {
        copy_str(err, err_buf, err_cap);
        return nullptr;
    }
    return wrap_table(std::move(tbl));
}

/* ── Apache Arrow IPC Stream & File Format ───────────────────────────────── */

BROTABLE_API bool bt_serialize_arrow_ipc(const bt_snapshot_t* snap,
                                         uint8_t** out_buf, size_t* out_size,
                                         char* err_buf, size_t err_cap) {
    if (!snap || !snap->snap || !out_buf || !out_size) {
        copy_str("invalid Arrow IPC arguments", err_buf, err_cap);
        return false;
    }
    std::vector<uint8_t> bytes;
    std::string err;
    if (!brotable::serializeArrowIpcStream(*snap->snap, bytes, &err)) {
        copy_str(err, err_buf, err_cap);
        return false;
    }
    uint8_t* heap = static_cast<uint8_t*>(std::malloc(bytes.size()));
    if (!heap && !bytes.empty()) {
        copy_str("out of memory", err_buf, err_cap);
        return false;
    }
    if (!bytes.empty()) std::memcpy(heap, bytes.data(), bytes.size());
    *out_buf = heap;
    *out_size = bytes.size();
    return true;
}

BROTABLE_API void bt_free_bytes(void* ptr) {
    std::free(ptr);
}

BROTABLE_API bt_table_t* bt_deserialize_arrow_ipc(const uint8_t* data, size_t size,
                                                  char* err_buf, size_t err_cap) {
    std::shared_ptr<brotable::Table> tbl;
    std::string err;
    if (!brotable::deserializeArrowIpcStream(data, size, tbl, &err)) {
        copy_str(err, err_buf, err_cap);
        return nullptr;
    }
    return wrap_table(std::move(tbl));
}

BROTABLE_API bool bt_save_arrow_ipc_file(const bt_snapshot_t* snap, const char* path,
                                         char* err_buf, size_t err_cap) {
    if (!snap || !snap->snap || !path) {
        copy_str("null snapshot or path", err_buf, err_cap);
        return false;
    }
    std::string err;
    const bool ok = brotable::saveArrowIpcFile(*snap->snap, path, &err);
    if (!ok) copy_str(err, err_buf, err_cap);
    return ok;
}

BROTABLE_API bt_table_t* bt_load_arrow_ipc_file(const char* path,
                                                char* err_buf, size_t err_cap) {
    if (!path) {
        copy_str("null path", err_buf, err_cap);
        return nullptr;
    }
    std::string err;
    auto tbl = brotable::loadArrowIpcFile(path, &err);
    if (!tbl) {
        copy_str(err, err_buf, err_cap);
        return nullptr;
    }
    return wrap_table(std::move(tbl));
}

BROTABLE_API bt_snapshot_t* bt_mmap_arrow_ipc_file(const char* path,
                                                   char* err_buf, size_t err_cap) {
    if (!path) {
        copy_str("null path", err_buf, err_cap);
        return nullptr;
    }
    std::string err;
    auto snap = brotable::mmapArrowIpcFile(path, &err);
    if (!snap) {
        copy_str(err, err_buf, err_cap);
        return nullptr;
    }
    auto* wrap = new bt_snapshot_t();
    wrap->snap = std::move(snap);
    return wrap;
}

}  // extern "C"
