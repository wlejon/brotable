#pragma once

// brotable's JavaScript API (`bro.table`) for a bronze host: the brotable_api
// library, built when BROTABLE_ENABLE_API is on. The shape a program sees is
// documented in bro's docs/table-api.js.

#include "embed/embed.h"
#include "embed/embed_object_builder.h"

#include <brotable/table.h>
#include <brotable/table_timeline.h>

#include <functional>
#include <memory>
#include <string>

namespace brotable::api {

/// Mounts `bro.table` into the current bronze realm (creating `bro` when the
/// realm has none). Once per realm; its classes are per realm too.
void installTable();

/// The host's resolver for the paths a program names (load, save, CSV,
/// Parquet, Arrow IPC): app-relative, a mount, or absolute. Without one a
/// path is used as given. A path written resolves its directory and keeps
/// the file name.
void setPathResolver(std::function<std::string(const std::string&)> resolver);

/// Members a host adds to bro.table's classes and namespace, for what it
/// joins tables to (another library's values). Each callback runs as the
/// class or namespace is built in a realm, after brotable's own members, so
/// register before installTable.
struct Extension {
    void (*table)(bronze::embed::ObjectBuilder& tablePrototype) = nullptr;
    void (*snapshot)(bronze::embed::ObjectBuilder& snapshotPrototype) = nullptr;
    void (*ns)(bronze::embed::ObjectBuilder& tableNamespace) = nullptr;
    void (*timeline)(bronze::embed::ObjectBuilder& timelinePrototype) = nullptr;
};
/// Adds `ext`; one already added (the same callbacks) is not added twice.
void addExtension(const Extension& ext);

/// The table behind a Table, or null for any other value.
std::shared_ptr<Table> tableOf(bronze::Value v);
/// The snapshot behind a TableSnapshot (null for any other value, and for
/// one closed).
std::shared_ptr<const TableSnapshot> snapshotOf(bronze::Value v);
/// A TableSnapshot's snapshot, or a Table's current one.
std::shared_ptr<const TableSnapshot> snapshotOrTableOf(bronze::Value v);
/// The TableTimeline behind a Timeline handle, or null for any other value.
std::shared_ptr<TableTimeline> timelineOf(bronze::Value v);
/// A Table / TableSnapshot for the current realm holding `table` / `snapshot`.
bronze::Value wrapTable(std::shared_ptr<Table> table);
bronze::Value wrapSnapshot(std::shared_ptr<const TableSnapshot> snapshot);
/// A column named by index or name: its index in `schema`, or -1.
int resolveColumnArg(const Schema& schema, bronze::Value arg);

// ---- Access -----------------------------------------------------------------------
//
// Which paths a program may read or write is the host's decision: every native
// that takes a path asks the host's access gate, bronze::embed::checkAccess
// (embed/embed_access.h), with the path resolved (setPathResolver), absolute
// and lexically normal (UTF-8), on the JS thread that made the call, before
// any file is opened. With no gate installed every path is allowed.
//
//   Read   load, mmap, fromCSVFile, fromParquetFile, loadBundle, mmapBundle,
//          loadArrowIpc, mmapArrowIpc, loadTimeline
//   Write  Table/TableSnapshot save, saveParquet, saveBundle, saveArrowIpc;
//          Timeline save
//
// A refusal throws bronze::embed's access error: an Error whose `message` is
// the gate's sentence, `code` "EACCES" and `path` the absolute path asked about.

}  // namespace brotable::api
