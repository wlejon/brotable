#ifndef BROTABLE_BROTABLE_C_H
#define BROTABLE_BROTABLE_C_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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
    BT_COL_STRING = 7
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
BROTABLE_API void bt_reactive_destroy(bt_reactive_t* rq);
BROTABLE_API bool bt_reactive_is_dirty(const bt_reactive_t* rq);
BROTABLE_API const bt_table_t* bt_reactive_refresh(bt_reactive_t* rq,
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

#ifdef __cplusplus
}
#endif

#endif /* BROTABLE_BROTABLE_C_H */
