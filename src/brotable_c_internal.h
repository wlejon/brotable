#pragma once

#include "brotable/brotable.h"
#include "brotable/brotable_c.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>

namespace brotable::capi {

inline void copy_str(const std::string& src, char* dst, size_t cap) {
    if (dst && cap > 0) {
        size_t n = std::min(src.size(), cap - 1);
        if (n > 0) std::memcpy(dst, src.data(), n);
        dst[n] = '\0';
    }
}

inline brotable::ColType to_cpp_col_type(bt_col_type_t t) {
    return static_cast<brotable::ColType>(t);
}

inline brotable::ScalarValue to_cpp_scalar(const bt_value_t& v) {
    if (v.is_null) return brotable::ScalarValue::makeNull();
    switch (v.type) {
        case BT_COL_I32: return brotable::ScalarValue::makeI32(static_cast<int32_t>(v.i64));
        case BT_COL_U32: return brotable::ScalarValue::makeU32(static_cast<uint32_t>(v.u64));
        case BT_COL_I64: return brotable::ScalarValue::makeI64(v.i64);
        case BT_COL_U64: return brotable::ScalarValue::makeU64(v.u64);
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

inline void to_c_scalar(const brotable::ScalarValue& sv, std::string* ring, size_t ring_size,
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

inline brotable::ExecOptions to_cpp_exec_opts(const bt_exec_options_t* opts) {
    brotable::ExecOptions out;
    if (!opts) return out;
    out.useJit = opts->use_jit;
    out.useIndexes = opts->use_indexes;
    out.useParallel = opts->use_parallel;
    return out;
}

}  // namespace brotable::capi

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
