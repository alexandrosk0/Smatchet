// AppController_FieldIconPath.cpp — field-icon asset-path resolver extracted from
// AppController.cpp (behavior-preserving TU split, plan
// docs/plans/appcontroller-clusters-followup.md). The method DECLARATION stays in
// AppController.h; only the definition and its two file-local helpers moved, so linkage
// and behavior are identical. The two helpers are used exclusively by this resolver, so
// they move with it in a fresh anonymous namespace. This TU never touches the pImpl, so it
// does not need the companion-TU subsystem superset.
// clang-format off
// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=behavior-preserving TU split of AppController.cpp, a companion TU defining the AppController field-icon path resolver needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
// clang-format on

#include "ConfigManager.h"
#include "FieldIconPathScope.h"
#include "FileIo.h"
#include "Logger.h"
#include "LuaImagePathPolicyPure.h"
#include "TunableLimits.h"
#include "StringUtil.h"

#include <ghc/filesystem.hpp>

#include <string>
#include <system_error>

namespace {

using smatchet::field_icon::HasFolderPrefix;
using smatchet::field_icon::IsLexicallyInside;

// True when absStr is inside the Lua scripts directory or the runtime-asset directory.
// Both roots are weakly-canonicalised before the case-insensitive prefix compare.
bool FieldIconPathIsAllowed(const std::string& absStr, const std::string& luaScriptsDirectory) {
    namespace fs = ghc::filesystem;
    std::error_code ec;

    if (!luaScriptsDirectory.empty()) {

        const fs::path scriptsRoot = fs::weakly_canonical(fs::path(luaScriptsDirectory), ec);

        if (!ec && HasFolderPrefix(absStr, scriptsRoot.string())) {

            return true;
        }

        ec.clear();
    }

    const std::string base = smatchet::fileio::PathAsUtf8(ConfigManager::GetRuntimeAssetDirectory());

    if (!base.empty()) {

        const fs::path baseRoot = fs::weakly_canonical(fs::path(base), ec);

        if (!ec && HasFolderPrefix(absStr, baseRoot.string())) {

            return true;
        }

        ec.clear();
    }

    return false;
}

// The same roots by text alone, each as configured and in its real form. Only the roots themselves are looked up on
// the disk, never `path`.
bool FieldIconPathIsAllowedByText(const ghc::filesystem::path& path, const std::string& luaScriptsDirectory) {
    for (const std::string& root :
         {luaScriptsDirectory, smatchet::fileio::PathAsUtf8(ConfigManager::GetRuntimeAssetDirectory())}) {
        if (root.empty()) {
            continue;
        }
        if (IsLexicallyInside(path, root)) {
            return true;
        }
        std::error_code ec;
        const ghc::filesystem::path real = ghc::filesystem::weakly_canonical(ghc::filesystem::path(root), ec);
        if (!ec && IsLexicallyInside(path, real.string())) {
            return true;
        }
    }
    return false;
}

} // namespace

std::string AppController::ResolveFieldIconAssetPath(const std::string& pathOrUrl) const {

    namespace fs = ghc::filesystem;

    {
        auto cit = fieldIconAssetPathCache_.find(pathOrUrl);
        if (cit != fieldIconAssetPathCache_.end()) {
            return cit->second;
        }
    }

    const std::string t = TrimCopyAsciiWhitespace(pathOrUrl);
    // User-tunable cap (limits::Get().FieldIconPathCacheMax, default 256), read once per call.
    const std::size_t pathCacheCap = static_cast<std::size_t>(smatchet::limits::Get().FieldIconPathCacheMax);

    if (t.empty()) {

        return std::string();
    }

    if (t.rfind("https://", 0) == 0 || t.rfind("http://", 0) == 0) {

        if (fieldIconAssetPathCache_.size() >= pathCacheCap) {
            fieldIconAssetPathCache_.clear();
        }
        fieldIconAssetPathCache_.emplace(pathOrUrl, t);
        return t;
    }

    std::error_code ec;

    // The real path of `path` when it lies in an allowed folder, else empty. The text is checked first, so that a path
    // outside those folders (another computer on Windows) is never looked up.
    auto resolveAllowed = [&](const fs::path& path) -> std::string {
        if (!LuaImagePathPolicyPure::IsNetworkOrDevicePath(t.c_str()) &&
            FieldIconPathIsAllowedByText(path, luaScriptsDirectory_)) {
            const fs::path real = fs::weakly_canonical(path, ec);
            if (!ec && FieldIconPathIsAllowed(real.string(), luaScriptsDirectory_)) {
                return real.string();
            }
        }
        // Once per path: the caller keeps the answer.
        LOG_WARN("Image path refused, it is not in the app folder or the Scripts folder: %s", t.c_str());
        return std::string();
    };

    fs::path inp(t);

    if (!inp.is_absolute()) {

        if (luaScriptsDirectory_.empty()) {

            return std::string();
        }

        std::string rel = t;

        if (rel.size() >= 7 && HasFolderPrefix(rel, "Scripts")) {

            rel = rel.size() == 7 ? std::string() : rel.substr(8);
        }

        const fs::path combined = fs::path(luaScriptsDirectory_) / fs::path(rel);

        const std::string out = resolveAllowed(combined);
        if (fieldIconAssetPathCache_.size() >= pathCacheCap) {
            fieldIconAssetPathCache_.clear();
        }
        fieldIconAssetPathCache_.emplace(pathOrUrl, out);
        return out;
    }

    const std::string out = resolveAllowed(inp);
    if (fieldIconAssetPathCache_.size() >= pathCacheCap) {
        fieldIconAssetPathCache_.clear();
    }
    fieldIconAssetPathCache_.emplace(pathOrUrl, out);
    return out;
}
