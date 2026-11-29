#pragma once

#include <stdint.h>

#ifndef ARROW_C_DATA_INTERFACE
#define ARROW_C_DATA_INTERFACE

#define ARROW_FLAG_DICTIONARY_ORDERED 1
#define ARROW_FLAG_NULLABLE 2
#define ARROW_FLAG_MAP_KEYS_SORTED 4

struct ArrowSchema {
    const char* format;
    const char* name;
    const char* metadata;
    int64_t flags;
    int64_t n_children;
    struct ArrowSchema** children;
    struct ArrowSchema* dictionary;

    void (*release)(struct ArrowSchema*);
    void* private_data;
};

struct ArrowArray {
    int64_t length;
    int64_t null_count;
    int64_t offset;
    int64_t n_buffers;
    int64_t n_children;
    const void** buffers;
    struct ArrowArray** children;
    struct ArrowArray* dictionary;

    void (*release)(struct ArrowArray*);
    void* private_data;
};

#endif /* ARROW_C_DATA_INTERFACE */

#ifndef ARROW_C_STREAM_INTERFACE
#define ARROW_C_STREAM_INTERFACE

struct ArrowArrayStream {
    int (*get_schema)(struct ArrowArrayStream*, struct ArrowSchema* out);
    int (*get_next)(struct ArrowArrayStream*, struct ArrowArray* out);
    const char* (*get_last_error)(struct ArrowArrayStream*);
    void (*release)(struct ArrowArrayStream*);
    void* private_data;
};

#endif /* ARROW_C_STREAM_INTERFACE */

#ifdef __cplusplus

#include "brotable/table.h"

#include <cstddef>
#include <memory>
#include <string>

namespace brotable {

// Build a brotable Schema from an Arrow struct schema ("+s").
bool inferSchemaFromArrow(const ArrowSchema* schema,
                          Schema& outSchema,
                          std::string* outError = nullptr);

// Export a single frozen chunk to Apache Arrow C Data Interface structs.
// Fixed-width columns without tombstones expose chunk data buffers zero-copy
// by retaining shared_ptr<const ColumnChunk> inside ArrowArray::private_data.
bool exportChunkToArrow(const TableSnapshot& snap,
                        size_t chunkIdx,
                        ArrowSchema* outSchema,
                        ArrowArray* outArray,
                        std::string* outError = nullptr);

// Export an entire TableSnapshot as an ArrowArrayStream yielding one
// record batch per non-empty chunk.
bool exportSnapshotToArrowStream(std::shared_ptr<const TableSnapshot> snap,
                                 ArrowArrayStream* outStream,
                                 std::string* outError = nullptr);

// Import an Arrow struct record batch into an existing Table.
// Numeric fixed-width columns with zero offset and zero nulls are attached
// zero-copy via ColumnChunk::createMapped anchored to an ArrowArray releaser.
bool importFromArrow(Table& table,
                     const ArrowSchema* schema,
                     const ArrowArray* array,
                     std::string* outError = nullptr);

// Consume all batches from an ArrowArrayStream into an existing Table.
// Calls chunk.release on each consumed batch and stream->release on exit.
bool importFromArrowStream(Table& table,
                           ArrowArrayStream* stream,
                           std::string* outError = nullptr);

// Convenience: infer Schema from stream->get_schema and load all batches into
// a newly created Table.
std::shared_ptr<Table> tableFromArrowStream(ArrowArrayStream* stream,
                                            std::string* outError = nullptr);

}  // namespace brotable

#endif /* __cplusplus */
