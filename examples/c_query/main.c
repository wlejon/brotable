#include "brotable/brotable_c.h"

#include <stdio.h>
#include <stdlib.h>

int main(void) {
    bt_column_def_t cols[3] = {
        {"id",    BT_COL_I64},
        {"tag",   BT_COL_STRING},
        {"value", BT_COL_F64}
    };
    bt_table_t* tbl = bt_table_create(cols, 3);

    const char* tags[4] = {"frame", "jit", "frame", "jit"};
    double vals[4] = {12.5, 42.0, 17.5, 58.0};
    for (int i = 0; i < 4; ++i) {
        bt_value_t row[3] = {
            bt_val_i64(i + 1),
            bt_val_string(tags[i]),
            bt_val_f64(vals[i])
        };
        bt_table_append_row(tbl, row, 3, NULL);
    }

    bt_plan_t* plan = bt_plan_create();
    uint32_t c_tag = bt_plan_expr_col(plan, "tag", 0);
    uint32_t c_val = bt_plan_expr_col(plan, "value", 0);
    bt_plan_add_group_key(plan, c_tag, "tag");
    bt_plan_add_agg(plan, BT_AGG_SUM, c_val, "sum_val");
    bt_plan_add_order_by(plan, bt_plan_expr_col(plan, "sum_val", 0), true);

    bt_reactive_t* rq = bt_reactive_create(tbl, plan, NULL);
    bt_refresh_stats_t st = {0};
    const bt_table_t* res = bt_reactive_refresh(rq, &st);

    printf("brotable %s | rows=%zu\n", bt_version_string(), bt_table_row_count(res));
    for (size_t r = 0; r < bt_table_row_count(res); ++r) {
        bt_value_t k, sum;
        bt_table_get_cell_at_row(res, r, 0, &k);
        bt_table_get_cell_at_row(res, r, 1, &sum);
        printf("  tag=%s sum=%.1f\n", k.str ? k.str : "", sum.f64);
    }

    bt_reactive_destroy(rq);
    bt_plan_destroy(plan);
    bt_table_destroy(tbl);
    return 0;
}
