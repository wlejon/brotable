#pragma once

// Argument readers and number conversions for bro.table's natives.

#include "embed/embed.h"
#include "embed/embed_host_class.h"
#include "embed/embed_object_builder.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace brotable::api {

namespace ev = bronze::embed;
using Value = bronze::Value;
using ObjectBuilder = bronze::embed::ObjectBuilder;
using ArrayBuilder = bronze::embed::ArrayBuilder;
using HostClass = bronze::embed::HostClass;
using bronze::embed::hostArrayOf;

// ECMA-262 ToUint32 / ToInt32 (7.1.7, 7.1.6): NaN and ±Infinity are 0, the
// value truncates toward zero and is taken modulo 2^32.
inline uint32_t jsToUint32(double d) {
    if (d > -9223372036854775808.0 && d < 9223372036854775808.0)
        return static_cast<uint32_t>(static_cast<int64_t>(d));
    if (!std::isfinite(d)) return 0;
    const double m = std::fmod(std::trunc(d), 4294967296.0);
    return static_cast<uint32_t>(static_cast<int64_t>(m));
}

inline int32_t jsToInt32(double d) {
    return static_cast<int32_t>(jsToUint32(d));
}

// An object or NaN reads as 0: embed::toDouble on an object is a hard error,
// and a missing argument arrives as undefined.
inline double numAt(std::span<const Value> args, size_t i) {
    if (i >= args.size()) return 0.0;
    Value v = args[i];
    if (v.isNumber()) {
        double d = v.asNumber();
        return std::isnan(d) ? 0.0 : d;
    }
    if (v.isObject()) return 0.0;
    double d = ev::toDouble(v);
    return std::isnan(d) ? 0.0 : d;
}

inline uint32_t u32At(std::span<const Value> args, size_t i) {
    return jsToUint32(numAt(args, i));
}

inline int64_t i64At(std::span<const Value> args, size_t i) {
    if (i >= args.size()) return 0;
    if (args[i].isNumber()) {
        const double d = args[i].asNumber();
        if (d > -9223372036854775808.0 && d < 9223372036854775808.0) return static_cast<int64_t>(d);
    }
    return ev::toInt64(args[i]);
}

inline Value argAt(std::span<const Value> args, size_t i) {
    return i < args.size() ? args[i] : ev::undefined();
}

// Was argument `i` supplied? Compiled code calling through the direct path
// pads parameters the call site left off with undefined, so this is not
// `i < args.size()`.
inline bool hasArg(std::span<const Value> args, size_t i) {
    return i < args.size() && !args[i].isUndefined();
}

inline Value makeEmptyArray() {
    return ev::hostArrayOf(0, [](size_t) { return ev::undefined(); });
}

}  // namespace brotable::api
