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

    /* ── Timeline, Graph/Dominators, Window, Stream/Pack & Arrow C11 checks ── */
    char err_msg[256] = {0};

    /* 1. Timeline */
    bt_column_def_t tl_cols[2] = {{"id", BT_COL_I64}, {"val", BT_COL_F64}};
    bt_table_t* tl_tbl = bt_table_create(tl_cols, 2);
    bt_timeline_options_t tl_opts = {2, 0};
    bt_timeline_t* tl = bt_timeline_create(tl_tbl, &tl_opts);
    check(tl != NULL, "timeline create");
    bt_value_t tv[2];
    tv[0] = (bt_value_t){BT_COL_I64, false, 1, 0, 0.0, NULL};
    tv[1] = (bt_value_t){BT_COL_F64, false, 0, 0, 10.0, NULL};
    bt_row_loc_t tloc = bt_timeline_append_row(tl, tv, 2);
    check(bt_timeline_commit(tl, 1, "init"), "timeline commit 1");
    check(bt_timeline_update_cell(tl, tloc, 1, (bt_value_t){BT_COL_F64, false, 0, 0, 42.0, NULL}),
          "timeline update");
    check(bt_timeline_commit(tl, 2, "upd"), "timeline commit 2");
    check(bt_timeline_tick_count(tl) == 2, "timeline 2 ticks");
    bt_snapshot_t* past_snap = bt_timeline_snapshot_at(tl, 1);
    check(past_snap != NULL && bt_snapshot_row_count(past_snap) == 1, "timeline snapshot at 1");
    bt_table_t* past_tbl = bt_timeline_materialize_at(tl, 1);
    bt_value_t cell_val = bt_val_null();
    check(past_tbl != NULL && bt_table_get_cell(past_tbl, tloc, 1, &cell_val) &&
          approx(cell_val.f64, 10.0),
          "timeline past val == 10");
    bt_table_destroy(past_tbl);
    bt_snapshot_destroy(past_snap);
    bt_timeline_destroy(tl);
    bt_table_destroy(tl_tbl);

    /* 2. Graph + Dominator tree */
    bt_column_def_t e_cols[2] = {{"src", BT_COL_I64}, {"dst", BT_COL_I64}};
    bt_table_t* e_tbl = bt_table_create(e_cols, 2);
    bt_value_t ev[2];
    ev[0] = (bt_value_t){BT_COL_I64, false, 0, 0, 0.0, NULL};
    ev[1] = (bt_value_t){BT_COL_I64, false, 1, 0, 0.0, NULL};
    bt_table_append_row(e_tbl, ev, 2, NULL);
    ev[1].i64 = 2;
    bt_table_append_row(e_tbl, ev, 2, NULL);
    ev[0].i64 = 1;
    ev[1].i64 = 3;
    bt_table_append_row(e_tbl, ev, 2, NULL);
    ev[0].i64 = 2;
    ev[1].i64 = 3;
    bt_table_append_row(e_tbl, ev, 2, NULL);
    bt_snapshot_t* e_snap = bt_table_snapshot(e_tbl);
    bt_graph_options_t g_opts;
    bt_graph_options_init(&g_opts);
    bt_graph_t* graph = bt_graph_create(e_snap, &g_opts, err_msg, sizeof(err_msg));
    check(graph != NULL, "graph create");
    check(bt_graph_node_count(graph) == 4 && bt_graph_edge_count(graph) == 4, "graph counts");
    int64_t bfs_root = 0;
    bt_table_t* bfs_tbl = bt_graph_bfs(graph, &bfs_root, 1, 10, false);
    check(bfs_tbl != NULL && bt_table_row_count(bfs_tbl) == 4, "graph bfs rows");
    bt_table_t* dom_tbl = bt_graph_dominators(graph, 0, NULL, NULL, NULL);
    check(dom_tbl != NULL && bt_table_row_count(dom_tbl) == 4, "graph dom rows");
    bt_table_destroy(dom_tbl);
    bt_table_destroy(bfs_tbl);
    bt_graph_destroy(graph);
    bt_snapshot_destroy(e_snap);
    bt_table_destroy(e_tbl);

    /* 3. Window evaluation */
    bt_column_def_t w_cols[2] = {{"k", BT_COL_I64}, {"v", BT_COL_F64}};
    bt_table_t* w_tbl = bt_table_create(w_cols, 2);
    for (int i = 0; i < 3; ++i) {
        bt_value_t r[2] = {
            {BT_COL_I64, false, i, 0, 0.0, NULL},
            {BT_COL_F64, false, 0, 0, (double)(i + 1) * 10.0, NULL}
        };
        bt_table_append_row(w_tbl, r, 2, NULL);
    }
    bt_snapshot_t* w_snap = bt_table_snapshot(w_tbl);
    bt_window_spec_t w_spec = {0};
    const char* ord_col = "k";
    w_spec.op = BT_WIN_CUM_SUM;
    w_spec.alias = "cum_v";
    w_spec.input_col = "v";
    w_spec.order_cols = &ord_col;
    w_spec.order_count = 1;
    bt_table_t* w_out = bt_window_evaluate(w_snap, &w_spec, 1, err_msg, sizeof(err_msg));
    check(w_out != NULL && bt_table_row_count(w_out) == 3, "window rows");
    check(bt_table_get_cell(w_out, (bt_row_loc_t){0, 2}, 2, &cell_val) &&
          approx(cell_val.f64, 60.0), "cumsum == 60");

    /* 4. StreamIngestor + Pack + Arrow Stream round-trip */
    bt_stream_options_t s_opts = {4, 16, false};
    bt_stream_t* st = bt_stream_create(w_cols, 2, &s_opts);
    int64_t ks[4] = {10, 11, 12, 13};
    double vs[4] = {1.5, 2.5, 3.5, 4.5};
    const void* col_ptrs[2] = {ks, vs};
    check(bt_stream_push_typed_batch(st, 4, col_ptrs) == 4, "stream push batch");
    bt_stream_flush(st);
    bt_table_t* s_tbl = bt_table_create(w_cols, 2);
    bt_snapshot_t* s_snap = bt_stream_drain_snapshot(st, s_tbl);
    check(s_snap != NULL && bt_snapshot_row_count(s_snap) == 4, "stream drain 4 rows");

    bt_pack_field_t pf;
    bt_pack_field_init(&pf, "v", BT_PACK_F32);
    bt_pack_spec_t pspec = {BT_PACK_AOS, &pf, 1, 0};
    float packed[4] = {0};
    bt_pack_result_t pres = bt_pack_snapshot_into(s_snap, &pspec, packed, sizeof(packed),
                                                  err_msg, sizeof(err_msg));
    check(pres.ok && pres.rows_packed == 4 && approx(packed[3], 4.5), "pack f32");

    struct ArrowArrayStream astream = {0};
    check(bt_export_snapshot_arrow_stream(s_snap, &astream, err_msg, sizeof(err_msg)),
          "export arrow stream");
    bt_table_t* a_tbl = bt_table_from_arrow_stream(&astream, err_msg, sizeof(err_msg));
    check(a_tbl != NULL && bt_table_row_count(a_tbl) == 4, "import arrow stream 4 rows");

    bt_table_destroy(a_tbl);
    bt_snapshot_destroy(s_snap);
    bt_table_destroy(s_tbl);
    bt_stream_destroy(st);
    bt_table_destroy(w_out);
    bt_snapshot_destroy(w_snap);
    bt_table_destroy(w_tbl);

    /* 5. U64 + Detached snapshot ReactiveQuery + Arrow IPC stream/file */
    bt_column_def_t u_cols[2] = {{"addr", BT_COL_U64}, {"bytes", BT_COL_F64}};
    bt_table_t* u_tbl = bt_table_create(u_cols, 2);
    for (uint64_t i = 0; i < 10; ++i) {
        bt_value_t uv[2] = {bt_val_u64(0xCAFE000000000000ULL + i), bt_val_f64((double)(i + 1) * 8.0)};
        bt_table_append_row(u_tbl, uv, 2, NULL);
    }
    bt_snapshot_t* u_snap = bt_table_snapshot(u_tbl);
    bt_plan_t* drq_plan = bt_plan_create();
    bt_plan_add_agg(drq_plan, BT_AGG_SUM, bt_plan_expr_col(drq_plan, "bytes", 0), "total_b");
    bt_reactive_t* drq = bt_reactive_create_detached(drq_plan, NULL);
    check(drq != NULL, "detached reactive create");
    bt_refresh_stats_t rstats2 = {0};
    const bt_table_t* rres = bt_reactive_refresh_snapshot(drq, u_snap, &rstats2);
    check(rres != NULL && rstats2.changed && bt_table_row_count(rres) == 1, "detached reactive first");
    bt_table_get_cell(rres, (bt_row_loc_t){0, 0}, 0, &cell_val);
    check(approx(cell_val.f64, 440.0), "detached reactive sum == 440");

    uint8_t* ipc_buf = NULL;
    size_t ipc_sz = 0;
    check(bt_serialize_arrow_ipc(u_snap, &ipc_buf, &ipc_sz, err_msg, sizeof(err_msg)),
          "c serialize arrow ipc");
    bt_table_t* ipc_tbl = bt_deserialize_arrow_ipc(ipc_buf, ipc_sz, err_msg, sizeof(err_msg));
    bt_free_bytes(ipc_buf);
    check(ipc_tbl != NULL && bt_table_row_count(ipc_tbl) == 10, "c deserialize arrow ipc");
    bt_table_get_cell(ipc_tbl, (bt_row_loc_t){0, 9}, 0, &cell_val);
    check(cell_val.u64 == 0xCAFE000000000009ULL, "c u64 roundtrip");

    const char* ipc_path = "/tmp/brotable_c_ipc_test.arrow";
    check(bt_save_arrow_ipc_file(u_snap, ipc_path, err_msg, sizeof(err_msg)), "c save arrow ipc file");
    bt_snapshot_t* ipc_msnap = bt_mmap_arrow_ipc_file(ipc_path, err_msg, sizeof(err_msg));
    check(ipc_msnap != NULL && bt_snapshot_row_count(ipc_msnap) == 10, "c mmap arrow ipc");
    bt_snapshot_destroy(ipc_msnap);
    remove(ipc_path);

    bt_table_destroy(ipc_tbl);
    bt_reactive_destroy(drq);
    bt_plan_destroy(drq_plan);
    bt_snapshot_destroy(u_snap);
    bt_table_destroy(u_tbl);

    printf("brotable C API test passed (%d checks)\n", g_checks);
    return 0;
}
