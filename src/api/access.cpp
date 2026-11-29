// The paths bro.table's natives read and write: resolved by the host's
// resolver (setPathResolver), then asked of the host's access gate
// (embed/embed_access.h; what each native asks is in api.h, "Access").

#include "table_internal.h"

#include "embed/embed_access.h"

#include <filesystem>
#include <utility>

namespace brotable::api {

namespace fs = std::filesystem;

namespace {

std::function<std::string(const std::string&)>& resolver() {
    static std::function<std::string(const std::string&)> r;
    return r;
}

std::string absoluteUtf8(const std::string& path) {
    const fs::path p(std::u8string(path.begin(), path.end()));
    std::error_code ec;
    fs::path abs = fs::absolute(p, ec);
    if (ec) abs = p;
    const std::u8string u = abs.lexically_normal().u8string();
    return std::string(u.begin(), u.end());
}

}  // namespace

void setPathResolver(std::function<std::string(const std::string&)> r) {
    resolver() = std::move(r);
}

std::string resolvePath(const std::string& src) {
    return resolver() ? resolver()(src) : src;
}

std::string resolveWritePath(const std::string& src) {
    const fs::path p(src);
    if (p.is_absolute() || !p.has_parent_path()) return resolvePath(src);
    const std::string dir = resolvePath(p.parent_path().generic_string());
    return (fs::path(dir) / p.filename()).generic_string();
}

void requirePathAccess(const std::string& path, bool write) {
    if (!ev::accessGateActive()) return;
    const std::string abs = absoluteUtf8(path);
    const std::string refused = ev::checkAccess(write ? ev::AccessKind::Write : ev::AccessKind::Read, abs);
    if (!refused.empty()) ev::throwAccessError(refused, "EACCES", abs);
}

std::string readableAssetPath(const std::string& src) {
    std::string path = resolvePath(src);
    requirePathAccess(path, false);
    return path;
}

}  // namespace brotable::api
