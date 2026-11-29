#pragma once

#include "brotable/query_exec.h"
#include "brotable/table.h"
#include "brotable/table_ingest_csv.h"
#include "brotable/table_ingest_parquet.h"
#include "brotable/table_io.h"
#include "brotable/table_io_bundle.h"
#include "brotable/table_reactive.h"

namespace brotable {

inline const char* version() noexcept { return "0.1.0"; }

}  // namespace brotable
