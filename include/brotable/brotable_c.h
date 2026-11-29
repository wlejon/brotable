#ifndef BROTABLE_BROTABLE_C_H
#define BROTABLE_BROTABLE_C_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "brotable/table_arrow.h"

#if defined(_WIN32)
#  if defined(BROTABLE_BUILDING_SHARED)
#    define BROTABLE_API __declspec(dllexport)
#  elif defined(BROTABLE_SHARED)
#    define BROTABLE_API __declspec(dllimport)
#  else
#    define BROTABLE_API
#  endif
#elif defined(BROTABLE_BUILDING_SHARED) || defined(BROTABLE_SHARED)
#  define BROTABLE_API __attribute__((visibility("default")))
#else
#  define BROTABLE_API
#endif

#define BROTABLE_VERSION_MAJOR 0
#define BROTABLE_VERSION_MINOR 1
#define BROTABLE_VERSION_PATCH 0

#ifdef __cplusplus
extern "C" {
#endif

BROTABLE_API const char* bt_version_string(void);
BROTABLE_API int bt_version_major(void);
BROTABLE_API int bt_version_minor(void);
BROTABLE_API int bt_version_patch(void);

typedef enum bt_col_type_t {
    BT_COL_I32    = 0,
    BT_COL_U32    = 1,
    BT_COL_I64    = 2,
    BT_COL_F32    = 3,
    BT_COL_F64    = 4,
    BT_COL_BOOL   = 5,
    BT_COL_DICT   = 6,
    BT_COL_STRING = 7,
    BT_COL_U64    = 8
} bt_col_type_t;

typedef enum bt_expr_op_t {
    BT_EXPR_COL_REF = 0,
    BT_EXPR_CONST,
    /* Unary */
    BT_EXPR_NEG,
    BT_EXPR_ABS,
    BT_EXPR_SQRT,
    BT_EXPR_FLOOR,
    BT_EXPR_CEIL,
    BT_EXPR_BIT_NOT,
    BT_EXPR_NOT,
    BT_EXPR_STR_LEN,
    BT_EXPR_IS_NULL,
    BT_EXPR_IS_NOT_NULL,
    /* Binary numeric / bitwise */
    BT_EXPR_ADD,
    BT_EXPR_SUB,
    BT_EXPR_MUL,
    BT_EXPR_DIV,
    BT_EXPR_MOD,
    BT_EXPR_BIT_AND,
    BT_EXPR_BIT_OR,
    BT_EXPR_BIT_XOR,
    BT_EXPR_SHL,
    BT_EXPR_SHR,
    BT_EXPR_USHR,
    /* Comparisons */
    BT_EXPR_EQ,
    BT_EXPR_NE,
    BT_EXPR_LT,
    BT_EXPR_LE,
    BT_EXPR_GT,
    BT_EXPR_GE,
    /* Logical / null handling */
    BT_EXPR_AND,
    BT_EXPR_OR,
    BT_EXPR_COALESCE,
    /* String comparisons / predicates */
    BT_EXPR_STR_EQ,
    BT_EXPR_STR_NE,
    BT_EXPR_STR_CONTAINS,
    BT_EXPR_STR_STARTS_WITH,
    BT_EXPR_STR_ENDS_WITH,
    /* Ternary */
    BT_EXPR_COND
} bt_expr_op_t;

typedef enum bt_agg_kind_t {
    BT_AGG_COUNT = 0,
    BT_AGG_SUM   = 1,
    BT_AGG_MIN   = 2,
    BT_AGG_MAX   = 3,
    BT_AGG_AVG   = 4
} bt_agg_kind_t;

typedef enum bt_join_kind_t {
    BT_JOIN_NONE  = 0,
    BT_JOIN_INNER = 1,
    BT_JOIN_LEFT  = 2
} bt_join_kind_t;

#define BT_INVALID_EXPR 0xFFFFFFFFu

typedef struct bt_column_def_t {
    const char* name;
    bt_col_type_t type;
} bt_column_def_t;

typedef struct bt_row_loc_t {
    uint32_t chunk_idx;
    uint32_t row_idx;
} bt_row_loc_t;

typedef struct bt_value_t {
    bt_col_type_t type;
    bool is_null;
    int64_t i64;
    uint64_t u64;
    double f64;
    const char* str;
} bt_value_t;

static inline bt_value_t bt_val_null(void) {
    bt_value_t v = {BT_COL_F64, true, 0, 0, 0.0, NULL};
    return v;
}
static inline bt_value_t bt_val_i32(int32_t x) {
    bt_value_t v = {BT_COL_I32, false, x, (uint32_t)x, (double)x, NULL};
    return v;
}
static inline bt_value_t bt_val_u32(uint32_t x) {
    bt_value_t v = {BT_COL_U32, false, (int64_t)x, x, (double)x, NULL};
    return v;
}
static inline bt_value_t bt_val_i64(int64_t x) {
    bt_value_t v = {BT_COL_I64, false, x, (uint64_t)x, (double)x, NULL};
    return v;
}
static inline bt_value_t bt_val_u64(uint64_t x) {
    bt_value_t v = {BT_COL_U64, false, (int64_t)x, x, (double)x, NULL};
    return v;
}
static inline bt_value_t bt_val_f32(float x) {
    bt_value_t v = {BT_COL_F32, false, 0, 0, (double)x, NULL};
    return v;
}
static inline bt_value_t bt_val_f64(double x) {
    bt_value_t v = {BT_COL_F64, false, 0, 0, x, NULL};
    return v;
}
static inline bt_value_t bt_val_bool(bool b) {
    bt_value_t v = {BT_COL_BOOL, false, b ? 1 : 0, b ? 1u : 0u, b ? 1.0 : 0.0, NULL};
    return v;
}
static inline bt_value_t bt_val_string(const char* s) {
    bt_value_t v = {BT_COL_STRING, false, 0, 0, 0.0, s};
    return v;
}

typedef struct bt_table_stats_t {
    size_t row_count;
    size_t allocated_rows;
    size_t tombstone_count;
    size_t chunk_count;
    size_t column_count;
    size_t fixed_bytes;
    size_t string_arena_bytes;
    size_t null_bitmap_bytes;
    size_t dict_entries;
    size_t hash_indexes;
    size_t range_indexes;
    size_t spatial_indexes;
} bt_table_stats_t;

typedef struct bt_exec_options_t {
    bool use_jit;
    bool use_indexes;
    bool use_parallel;
} bt_exec_options_t;

typedef struct bt_refresh_stats_t {
    bool changed;
    uint64_t version;
    size_t recomputed_chunks;
    size_t reused_chunks;
    bool used_incremental_agg;
    bool used_incremental_join;
} bt_refresh_stats_t;

typedef struct bt_table_t bt_table_t;
typedef struct bt_snapshot_t bt_snapshot_t;
typedef struct bt_plan_t bt_plan_t;
typedef struct bt_query_result_t bt_query_result_t;
typedef struct bt_reactive_t bt_reactive_t;

BROTABLE_API void bt_exec_options_init(bt_exec_options_t* opts);

/* Table lifecycle & metadata */
BROTABLE_API bt_table_t* bt_table_create(const bt_column_def_t* cols, size_t col_count);
BROTABLE_API void bt_table_destroy(bt_table_t* table);
BROTABLE_API size_t bt_table_row_count(const bt_table_t* table);
BROTABLE_API size_t bt_table_col_count(const bt_table_t* table);
BROTABLE_API uint64_t bt_table_version(const bt_table_t* table);
BROTABLE_API int bt_table_find_col(const bt_table_t* table, const char* name);
BROTABLE_API const char* bt_table_col_name(const bt_table_t* table, size_t col_idx);
BROTABLE_API bt_col_type_t bt_table_col_type(const bt_table_t* table, size_t col_idx);

/* Mutations & cell access (string pointers returned inside out->str stay valid until next cell read) */
BROTABLE_API bool bt_table_append_row(bt_table_t* table, const bt_value_t* vals,
                                      size_t count, bt_row_loc_t* out_loc);
BROTABLE_API bool bt_table_update_cell(bt_table_t* table, bt_row_loc_t loc,
                                       size_t col_idx, bt_value_t val);
BROTABLE_API bool bt_table_remove_row(bt_table_t* table, bt_row_loc_t loc);
BROTABLE_API bool bt_table_get_cell(const bt_table_t* table, bt_row_loc_t loc,
                                    size_t col_idx, bt_value_t* out);
BROTABLE_API bool bt_table_get_cell_at_row(const bt_table_t* table, size_t alive_ordinal,
                                           size_t col_idx, bt_value_t* out);
BROTABLE_API void bt_table_compact(bt_table_t* table);
BROTABLE_API void bt_table_clear(bt_table_t* table);
BROTABLE_API bool bt_table_stats(const bt_table_t* table, bt_table_stats_t* out);

/* Secondary indexes */
BROTABLE_API bool bt_table_create_hash_index(bt_table_t* table, const char* col_name);
BROTABLE_API bool bt_table_create_range_index(bt_table_t* table, const char* col_name);
BROTABLE_API bool bt_table_create_spatial_index(bt_table_t* table, const char* name,
                                                const char* const* cols, size_t dim,
                                                double cell_size);

/* Snapshots */
BROTABLE_API bt_snapshot_t* bt_table_snapshot(const bt_table_t* table);
BROTABLE_API void bt_snapshot_destroy(bt_snapshot_t* snap);
BROTABLE_API size_t bt_snapshot_row_count(const bt_snapshot_t* snap);
BROTABLE_API size_t bt_snapshot_col_count(const bt_snapshot_t* snap);

/* Query Plan builder */
BROTABLE_API bt_plan_t* bt_plan_create(void);
BROTABLE_API void bt_plan_destroy(bt_plan_t* plan);
BROTABLE_API uint32_t bt_plan_expr_col(bt_plan_t* plan, const char* name, uint32_t side);
BROTABLE_API uint32_t bt_plan_expr_lit(bt_plan_t* plan, bt_value_t val);
BROTABLE_API uint32_t bt_plan_expr_un(bt_plan_t* plan, bt_expr_op_t op, uint32_t a);
BROTABLE_API uint32_t bt_plan_expr_bin(bt_plan_t* plan, bt_expr_op_t op, uint32_t a, uint32_t b);
BROTABLE_API uint32_t bt_plan_expr_cond(bt_plan_t* plan, uint32_t c, uint32_t t, uint32_t e);
BROTABLE_API void bt_plan_add_filter(bt_plan_t* plan, uint32_t expr);
BROTABLE_API void bt_plan_set_spatial_aabb(bt_plan_t* plan, const char* index_name,
                                           const double min_pt[3], const double max_pt[3]);
BROTABLE_API void bt_plan_set_spatial_radius(bt_plan_t* plan, const char* index_name,
                                             const double center[3], double radius);
BROTABLE_API void bt_plan_set_join(bt_plan_t* plan, bt_join_kind_t kind,
                                   const bt_snapshot_t* right,
                                   const char* const* left_keys,
                                   const char* const* right_keys,
                                   size_t key_count);
BROTABLE_API void bt_plan_add_group_key(bt_plan_t* plan, uint32_t expr, const char* alias);
BROTABLE_API void bt_plan_add_agg(bt_plan_t* plan, bt_agg_kind_t kind,
                                  uint32_t expr, const char* alias);
BROTABLE_API void bt_plan_add_select(bt_plan_t* plan, uint32_t expr, const char* alias);
BROTABLE_API void bt_plan_add_order_by(bt_plan_t* plan, uint32_t expr, bool descending);
BROTABLE_API void bt_plan_set_limit(bt_plan_t* plan, int64_t limit, int64_t offset);

/* Query execution */
BROTABLE_API bt_query_result_t* bt_query_execute(const bt_snapshot_t* snap,
                                                 const bt_plan_t* plan,
                                                 const bt_exec_options_t* opts);
BROTABLE_API void bt_query_result_destroy(bt_query_result_t* res);
BROTABLE_API bool bt_query_result_ok(const bt_query_result_t* res);
BROTABLE_API const char* bt_query_result_error(const bt_query_result_t* res);
BROTABLE_API const bt_table_t* bt_query_result_table(const bt_query_result_t* res);
BROTABLE_API bool bt_query_result_used_jit(const bt_query_result_t* res);
BROTABLE_API bool bt_query_result_used_simd(const bt_query_result_t* res);
BROTABLE_API bool bt_query_result_used_index(const bt_query_result_t* res);
BROTABLE_API bool bt_query_explain(const bt_snapshot_t* snap, const bt_plan_t* plan,
                                   const bt_exec_options_t* opts,
                                   char* strategy_buf, size_t strategy_cap,
                                   char* err_buf, size_t err_cap);

/* Reactive incremental query maintenance */
BROTABLE_API bt_reactive_t* bt_reactive_create(bt_table_t* table, const bt_plan_t* plan,
                                               const bt_exec_options_t* opts);
BROTABLE_API bt_reactive_t* bt_reactive_create_detached(const bt_plan_t* plan,
                                                        const bt_exec_options_t* opts);
BROTABLE_API void bt_reactive_destroy(bt_reactive_t* rq);
BROTABLE_API bool bt_reactive_is_dirty(const bt_reactive_t* rq);
BROTABLE_API const bt_table_t* bt_reactive_refresh(bt_reactive_t* rq,
                                                   bt_refresh_stats_t* out_stats);
BROTABLE_API const bt_table_t* bt_reactive_refresh_snapshot(bt_reactive_t* rq,
                                                            const bt_snapshot_t* snap,
                                                            bt_refresh_stats_t* out_stats);

/* Serialization & Ingest (CSV, Parquet, .brotable + mmap) */
BROTABLE_API bt_table_t* bt_ingest_csv_memory(const char* data, size_t size,
                                              char* err_buf, size_t err_cap);
BROTABLE_API bt_table_t* bt_ingest_csv_file(const char* path,
                                            char* err_buf, size_t err_cap);
BROTABLE_API bt_table_t* bt_ingest_parquet_file(const char* path,
                                                char* err_buf, size_t err_cap);
BROTABLE_API bool bt_save_parquet_file(const bt_snapshot_t* snap, const char* path,
                                       bool compress_lz4, char* err_buf, size_t err_cap);
BROTABLE_API bool bt_save_file(const bt_snapshot_t* snap, const char* path,
                               bool compress_lz4, char* err_buf, size_t err_cap);
BROTABLE_API bt_table_t* bt_load_file(const char* path, char* err_buf, size_t err_cap);
BROTABLE_API bt_snapshot_t* bt_mmap_file(const char* path, bool verify_checksum,
                                         char* err_buf, size_t err_cap);

/* ── Zero-Copy Chunks & Ring-Buffer Eviction ─────────────────────────────── */

typedef struct bt_zero_copy_col_t {
    const uint8_t* fixed_data;
    size_t fixed_bytes;
    const uint8_t* str_arena;
    size_t str_arena_bytes;
    const uint64_t* null_words;
    void (*release)(void* user_data);
    void* user_data;
} bt_zero_copy_col_t;

BROTABLE_API bool bt_table_append_zero_copy_chunk(bt_table_t* t,
                                                  uint32_t row_count,
                                                  const bt_zero_copy_col_t* cols,
                                                  size_t col_count,
                                                  char* err_buf, size_t err_cap);
BROTABLE_API size_t bt_table_evict_oldest_chunks(bt_table_t* t, size_t count);
BROTABLE_API bool bt_table_restore_row(bt_table_t* t, bt_row_loc_t loc,
                                       const bt_value_t* values, size_t value_count);

/* ── Temporal / Time-Travel Timeline ─────────────────────────────────────── */

typedef struct bt_timeline_t bt_timeline_t;

typedef struct bt_timeline_options_t {
    uint32_t keyframe_interval;
    size_t max_ticks;
} bt_timeline_options_t;

BROTABLE_API bt_timeline_t* bt_timeline_create(bt_table_t* table,
                                               const bt_timeline_options_t* opts);
BROTABLE_API void bt_timeline_destroy(bt_timeline_t* tl);
BROTABLE_API bt_row_loc_t bt_timeline_append_row(bt_timeline_t* tl,
                                                 const bt_value_t* values,
                                                 size_t value_count);
BROTABLE_API bool bt_timeline_update_cell(bt_timeline_t* tl, bt_row_loc_t loc,
                                          size_t col_idx, bt_value_t value);
BROTABLE_API bool bt_timeline_remove_row(bt_timeline_t* tl, bt_row_loc_t loc);
BROTABLE_API bool bt_timeline_commit(bt_timeline_t* tl, int64_t tick, const char* tag);
BROTABLE_API bool bt_timeline_commit_snapshot(bt_timeline_t* tl, int64_t tick, const char* tag);
BROTABLE_API size_t bt_timeline_tick_count(const bt_timeline_t* tl);
BROTABLE_API int64_t bt_timeline_min_tick(const bt_timeline_t* tl);
BROTABLE_API int64_t bt_timeline_max_tick(const bt_timeline_t* tl);
BROTABLE_API bt_snapshot_t* bt_timeline_snapshot_at(bt_timeline_t* tl, int64_t tick);
BROTABLE_API bt_table_t* bt_timeline_materialize_at(bt_timeline_t* tl, int64_t tick);
BROTABLE_API bool bt_timeline_save_file(const bt_timeline_t* tl, const char* path,
                                        char* err_buf, size_t err_cap);
BROTABLE_API bt_timeline_t* bt_timeline_load_file(const char* path,
                                                  char* err_buf, size_t err_cap);

/* ── CSR Graph Index & Dominator Trees ───────────────────────────────────── */

typedef struct bt_graph_t bt_graph_t;

typedef struct bt_graph_options_t {
    const char* src_col;
    const char* dst_col;
    const char* weight_col;
    bool directed;
    bool build_reverse;
} bt_graph_options_t;

BROTABLE_API void bt_graph_options_init(bt_graph_options_t* opts);
BROTABLE_API bt_graph_t* bt_graph_create(const bt_snapshot_t* edge_snap,
                                         const bt_graph_options_t* opts,
                                         char* err_buf, size_t err_cap);
BROTABLE_API void bt_graph_destroy(bt_graph_t* g);
BROTABLE_API bool bt_graph_refresh(bt_graph_t* g, const bt_snapshot_t* edge_snap,
                                   char* err_buf, size_t err_cap);
BROTABLE_API size_t bt_graph_node_count(const bt_graph_t* g);
BROTABLE_API size_t bt_graph_edge_count(const bt_graph_t* g);
BROTABLE_API uint32_t bt_graph_degree_out(const bt_graph_t* g, int64_t node_id);
BROTABLE_API uint32_t bt_graph_degree_in(const bt_graph_t* g, int64_t node_id);
BROTABLE_API bt_table_t* bt_graph_bfs(const bt_graph_t* g, const int64_t* roots,
                                      size_t root_count, uint32_t max_depth, bool reverse);
BROTABLE_API bool bt_graph_shortest_path(const bt_graph_t* g, int64_t src, int64_t dst,
                                         bool weighted, int64_t* out_nodes,
                                         size_t max_nodes, size_t* out_len,
                                         double* out_total_weight);
BROTABLE_API bt_table_t* bt_graph_connected_components(const bt_graph_t* g,
                                                       bool weakly_connected);
BROTABLE_API bt_table_t* bt_graph_dominators(const bt_graph_t* g, int64_t root,
                                             const bt_snapshot_t* node_snap,
                                             const char* node_id_col,
                                             const char* self_weight_col);
BROTABLE_API bool bt_graph_topological_sort(const bt_graph_t* g, int64_t* out_order,
                                            size_t max_nodes, size_t* out_len,
                                            bool* out_has_cycle);

/* ── Window Functions & Derived Columns ──────────────────────────────────── */

typedef enum bt_window_op_t {
    BT_WIN_ROW_NUMBER = 0,
    BT_WIN_RANK = 1,
    BT_WIN_DENSE_RANK = 2,
    BT_WIN_LAG = 3,
    BT_WIN_LEAD = 4,
    BT_WIN_DELTA = 5,
    BT_WIN_CUM_SUM = 6,
    BT_WIN_ROLLING_SUM = 7,
    BT_WIN_ROLLING_AVG = 8,
    BT_WIN_ROLLING_MIN = 9,
    BT_WIN_ROLLING_MAX = 10
} bt_window_op_t;

typedef struct bt_window_spec_t {
    bt_window_op_t op;
    const char* alias;
    const char* input_col;
    const char* const* partition_by;
    size_t partition_count;
    const char* const* order_cols;
    const bool* order_desc;
    size_t order_count;
    int32_t offset;
    uint32_t frame_preceding;
    uint32_t frame_following;
    bt_value_t default_value;
} bt_window_spec_t;

typedef struct bt_derived_spec_t {
    const char* name;
    bt_col_type_t output_type;
    uint32_t root_expr;
} bt_derived_spec_t;

BROTABLE_API void bt_plan_add_window(bt_plan_t* plan, const bt_window_spec_t* spec);
BROTABLE_API bt_table_t* bt_window_evaluate(const bt_snapshot_t* snap,
                                            const bt_window_spec_t* specs,
                                            size_t spec_count,
                                            char* err_buf, size_t err_cap);
BROTABLE_API bt_table_t* bt_materialize_derived(const bt_snapshot_t* snap,
                                                const bt_plan_t* expr_holder,
                                                const bt_derived_spec_t* specs,
                                                size_t spec_count,
                                                bool use_jit,
                                                char* err_buf, size_t err_cap);

/* ── Streaming Ingestor & Dense GPU/Typed Buffer Packer ──────────────────── */

typedef struct bt_stream_t bt_stream_t;

typedef struct bt_stream_options_t {
    size_t max_chunks;
    size_t max_pending_chunks;
    bool drop_on_overflow;
} bt_stream_options_t;

typedef struct bt_stream_stats_t {
    uint64_t rows_pushed;
    uint64_t rows_published;
    uint64_t chunks_published;
    uint64_t chunks_evicted;
    uint64_t dropped_rows;
    size_t pending_chunks;
} bt_stream_stats_t;

BROTABLE_API bt_stream_t* bt_stream_create(const bt_column_def_t* cols, size_t col_count,
                                           const bt_stream_options_t* opts);
BROTABLE_API void bt_stream_destroy(bt_stream_t* st);
BROTABLE_API bool bt_stream_push_row(bt_stream_t* st, const bt_value_t* values,
                                     size_t value_count);
BROTABLE_API size_t bt_stream_push_typed_batch(bt_stream_t* st, uint32_t count,
                                               const void* const* col_data);
BROTABLE_API void bt_stream_flush(bt_stream_t* st);
BROTABLE_API size_t bt_stream_drain(bt_stream_t* st, bt_table_t* target);
BROTABLE_API bt_snapshot_t* bt_stream_drain_snapshot(bt_stream_t* st, bt_table_t* target);
BROTABLE_API bt_stream_stats_t bt_stream_stats(const bt_stream_t* st);

typedef enum bt_pack_dtype_t {
    BT_PACK_F32 = 0,
    BT_PACK_F64 = 1,
    BT_PACK_I32 = 2,
    BT_PACK_U32 = 3
} bt_pack_dtype_t;

typedef enum bt_pack_layout_t {
    BT_PACK_AOS = 0,
    BT_PACK_SOA = 1
} bt_pack_layout_t;

typedef struct bt_pack_field_t {
    const char* col_name;
    int32_t col_idx;
    bt_pack_dtype_t dtype;
    double scale;
    double bias;
    uint32_t byte_offset;
} bt_pack_field_t;

typedef struct bt_pack_spec_t {
    bt_pack_layout_t layout;
    const bt_pack_field_t* fields;
    size_t field_count;
    uint32_t aos_stride_bytes;
} bt_pack_spec_t;

typedef struct bt_pack_result_t {
    bool ok;
    size_t rows_packed;
    size_t bytes_written;
    size_t stride_bytes;
    size_t chunks_touched;
} bt_pack_result_t;

BROTABLE_API void bt_pack_field_init(bt_pack_field_t* f, const char* col_name,
                                     bt_pack_dtype_t dtype);
BROTABLE_API size_t bt_pack_compute_bytes(const bt_pack_spec_t* spec, size_t row_count,
                                          size_t* out_stride);
BROTABLE_API bt_pack_result_t bt_pack_snapshot_into(const bt_snapshot_t* snap,
                                                    const bt_pack_spec_t* spec,
                                                    void* dst, size_t dst_bytes,
                                                    char* err_buf, size_t err_cap);
BROTABLE_API bt_pack_result_t bt_pack_dirty_chunks_into(const bt_snapshot_t* snap,
                                                        uint64_t since_version,
                                                        const bt_pack_spec_t* spec,
                                                        void* dst, size_t dst_bytes,
                                                        char* err_buf, size_t err_cap);

/* ── Apache Arrow C Data & C Stream Interop ──────────────────────────────── */

BROTABLE_API bool bt_export_chunk_arrow(const bt_snapshot_t* snap, size_t chunk_idx,
                                        struct ArrowSchema* out_schema,
                                        struct ArrowArray* out_array,
                                        char* err_buf, size_t err_cap);
BROTABLE_API bool bt_export_snapshot_arrow_stream(const bt_snapshot_t* snap,
                                                  struct ArrowArrayStream* out_stream,
                                                  char* err_buf, size_t err_cap);
BROTABLE_API bool bt_import_arrow(bt_table_t* t,
                                  const struct ArrowSchema* schema,
                                  const struct ArrowArray* array,
                                  char* err_buf, size_t err_cap);
BROTABLE_API bool bt_import_arrow_stream(bt_table_t* t,
                                         struct ArrowArrayStream* stream,
                                         char* err_buf, size_t err_cap);
BROTABLE_API bt_table_t* bt_table_from_arrow_stream(struct ArrowArrayStream* stream,
                                                    char* err_buf, size_t err_cap);

/* ── Apache Arrow IPC Stream & File Format ───────────────────────────────── */

BROTABLE_API bool bt_serialize_arrow_ipc(const bt_snapshot_t* snap,
                                         uint8_t** out_buf, size_t* out_size,
                                         char* err_buf, size_t err_cap);
BROTABLE_API void bt_free_bytes(void* ptr);
BROTABLE_API bt_table_t* bt_deserialize_arrow_ipc(const uint8_t* data, size_t size,
                                                  char* err_buf, size_t err_cap);
BROTABLE_API bool bt_save_arrow_ipc_file(const bt_snapshot_t* snap, const char* path,
                                         char* err_buf, size_t err_cap);
BROTABLE_API bt_table_t* bt_load_arrow_ipc_file(const char* path,
                                                char* err_buf, size_t err_cap);
BROTABLE_API bt_snapshot_t* bt_mmap_arrow_ipc_file(const char* path,
                                                   char* err_buf, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* BROTABLE_BROTABLE_C_H */
