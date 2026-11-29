#include "brotable/brotable_c.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;

static void check(int cond, const char* msg) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        exit(1);
    }
    ++g_checks;
}

static int approx(double a, double b) {
    return fabs(a - b) < 1e-4;
}

int main(void) {
    check(bt_version_major() == BROTABLE_VERSION_MAJOR, "version major matches");
    check(strcmp(bt_version_string(), "0.1.0") == 0, "version string");

    bt_column_def_t cols[5] = {
        {"id",    BT_COL_I64},
        {"group", BT_COL_STRING},
        {"x",     BT_COL_F64},
        {"y",     BT_COL_F64},
        {"score", BT_COL_F64}
    };
    bt_table_t* tbl = bt_table_create(cols, 5);
    check(tbl != NULL, "create table");
    check(bt_table_col_count(tbl) == 5, "5 columns");
    check(bt_table_find_col(tbl, "score") == 4, "find score col");

    bt_row_loc_t locs[4];
    for (int i = 0; i < 4; ++i) {
        const char* grp = (i % 2 == 0) ? "alpha" : "beta";
        bt_value_t row[5] = {
            bt_val_i64(i + 1),
            bt_val_string(grp),
            bt_val_f64((double)i * 10.0),
            bt_val_f64((double)i * 5.0),
            bt_val_f64(10.0 * (i + 1))
        };
        check(bt_table_append_row(tbl, row, 5, &locs[i]), "append row");
    }
    check(bt_table_row_count(tbl) == 4, "4 rows appended");

    check(bt_table_create_hash_index(tbl, "id"), "create hash index");
    check(bt_table_create_range_index(tbl, "score"), "create range index");
    const char* sp_cols[2] = {"x", "y"};
    check(bt_table_create_spatial_index(tbl, "pos", sp_cols, 2, 16.0), "create spatial index");

    /* Mutation & cell read */
    check(bt_table_update_cell(tbl, locs[1], 4, bt_val_f64(55.0)), "update score on row 1");
    bt_value_t v;
    check(bt_table_get_cell(tbl, locs[1], 4, &v) && approx(v.f64, 55.0), "read updated cell");
    check(bt_table_get_cell_at_row(tbl, 1, 1, &v) && strcmp(v.str, "beta") == 0,
          "read string cell by alive ordinal");

    /* Snapshot + filter + projection + JIT check */
    bt_snapshot_t* snap = bt_table_snapshot(tbl);
    check(snap != NULL && bt_snapshot_row_count(snap) == 4, "take snapshot");

    bt_plan_t* plan = bt_plan_create();
    uint32_t col_score = bt_plan_expr_col(plan, "score", 0);
    uint32_t col_id = bt_plan_expr_col(plan, "id", 0);
    uint32_t lit25 = bt_plan_expr_lit(plan, bt_val_f64(25.0));
    uint32_t pred = bt_plan_expr_bin(plan, BT_EXPR_GT, col_score, lit25);
    bt_plan_add_filter(plan, pred);
    bt_plan_add_select(plan, col_id, "id");
    bt_plan_add_select(plan, col_score, "score");
    bt_plan_add_order_by(plan, col_score, true);

    bt_exec_options_t eopts;
    bt_exec_options_init(&eopts);
    char strategy[128] = {0}, err[256] = {0};
    check(bt_query_explain(snap, plan, &eopts, strategy, sizeof(strategy), err, sizeof(err)),
          "explain query");
    check(strlen(strategy) > 0, "strategy non-empty");

    bt_query_result_t* res = bt_query_execute(snap, plan, &eopts);
    check(res != NULL && bt_query_result_ok(res), "execute query ok");
    const bt_table_t* out = bt_query_result_table(res);
    /* scores are [10, 55, 30, 40] -> >25 yields 3 rows sorted desc: 55, 40, 30 */
    check(bt_table_row_count(out) == 3, "filtered 3 rows");
    check(bt_table_get_cell_at_row(out, 0, 1, &v) && approx(v.f64, 55.0), "first sorted score == 55");
    bt_query_result_destroy(res);

    /* ReactiveQuery incremental refresh */
    bt_plan_t* rplan = bt_plan_create();
    uint32_t rcol_score = bt_plan_expr_col(rplan, "score", 0);
    uint32_t rcol_grp = bt_plan_expr_col(rplan, "group", 0);
    bt_plan_add_group_key(rplan, rcol_grp, "grp");
    bt_plan_add_agg(rplan, BT_AGG_SUM, rcol_score, "total");

    bt_reactive_t* rq = bt_reactive_create(tbl, rplan, &eopts);
    check(rq != NULL, "create ReactiveQuery");
    check(bt_reactive_is_dirty(rq), "initially dirty");
    bt_refresh_stats_t rstats = {0};
    const bt_table_t* rtbl = bt_reactive_refresh(rq, &rstats);
    check(rtbl != NULL && rstats.changed && bt_table_row_count(rtbl) == 2,
          "initial grouped refresh has 2 groups");
    check(!bt_reactive_is_dirty(rq), "clean after refresh");

    /* Remove row 0 ("alpha") and verify incremental refresh */
    check(bt_table_remove_row(tbl, locs[0]), "remove row 0");
    check(bt_reactive_is_dirty(rq), "dirty after remove_row");
    rtbl = bt_reactive_refresh(rq, &rstats);
    check(rtbl != NULL && rstats.changed, "incremental refresh reflects mutation");
    bt_reactive_destroy(rq);
    bt_plan_destroy(rplan);

    /* Spatial radius query */
    bt_plan_t* splan = bt_plan_create();
    double center[3] = {10.0, 5.0, 0.0};
    bt_plan_set_spatial_radius(splan, "pos", center, 1.0);
    bt_snapshot_t* snap2 = bt_table_snapshot(tbl);
    bt_query_result_t* sres = bt_query_execute(snap2, splan, &eopts);
    check(sres != NULL && bt_query_result_ok(sres), "spatial radius query ok");
    check(bt_query_result_used_index(sres), "spatial query used index");
    check(bt_table_row_count(bt_query_result_table(sres)) == 1, "spatial radius matched row 1");
    bt_query_result_destroy(sres);
    bt_plan_destroy(splan);

    /* CSV ingest */
    const char* csv = "name,val\nfoo,10\nbar,20\n";
    bt_table_t* csv_tbl = bt_ingest_csv_memory(csv, strlen(csv), err, sizeof(err));
    check(csv_tbl != NULL && bt_table_row_count(csv_tbl) == 2, "CSV ingest 2 rows");
    bt_table_destroy(csv_tbl);

    /* Parquet save + load round-trip */
    const char* pq_path = "/tmp/brotable_c_api_test.parquet";
    const char* bt_path = "/tmp/brotable_c_api_test.brotable";
    check(bt_save_parquet_file(snap, pq_path, true, err, sizeof(err)), "save parquet");
    bt_table_t* pq_tbl = bt_ingest_parquet_file(pq_path, err, sizeof(err));
    check(pq_tbl != NULL && bt_table_row_count(pq_tbl) == 4, "load parquet 4 rows");
    bt_table_destroy(pq_tbl);

    /* .brotable save (uncompressed v3) + mmap zero-copy round-trip */
    check(bt_save_file(snap, bt_path, false, err, sizeof(err)), "save uncompressed brotable");
    bt_snapshot_t* mmap_snap = bt_mmap_file(bt_path, true, err, sizeof(err));
    check(mmap_snap != NULL && bt_snapshot_row_count(mmap_snap) == 4, "mmap snapshot 4 rows");
    bt_snapshot_destroy(mmap_snap);

    remove(pq_path);
    remove(bt_path);

    bt_plan_destroy(plan);
    bt_snapshot_destroy(snap2);
    bt_snapshot_destroy(snap);
    bt_table_destroy(tbl);

    printf("brotable C API test passed (%d checks)\n", g_checks);
    return 0;
}
