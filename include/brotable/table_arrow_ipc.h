#pragma once

#include "brotable/table.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace brotable {

// Serializes a TableSnapshot into standard Apache Arrow IPC Streaming format
// (continuation 0xFFFFFFFF + FlatBuffers Schema / DictionaryBatch / RecordBatch messages
// with 64-byte aligned buffers + 0xFFFFFFFF 0x00000000 EOS marker).
bool serializeArrowIpcStream(const TableSnapshot& snap,
                             std::vector<uint8_t>& outBytes,
                             std::string* outError = nullptr);

// Deserializes an Apache Arrow IPC stream buffer into a mutable Table.
bool deserializeArrowIpcStream(const uint8_t* data,
                               size_t size,
                               std::shared_ptr<Table>& outTable,
                               std::string* outError = nullptr);

// Saves a TableSnapshot as a standard Apache Arrow IPC File ("ARROW1" header/footer).
bool saveArrowIpcFile(const TableSnapshot& snap,
                      const std::string& path,
                      std::string* outError = nullptr);

// Loads an Apache Arrow IPC File into a mutable Table.
std::shared_ptr<Table> loadArrowIpcFile(const std::string& path,
                                        std::string* outError = nullptr);

// Memory-maps an Apache Arrow IPC File and returns an immutable zero-copy TableSnapshot
// (dense non-null numeric & dict index columns map directly over file pages).
std::shared_ptr<const TableSnapshot> mmapArrowIpcFile(const std::string& path,
                                                      std::string* outError = nullptr);

}  // namespace brotable
