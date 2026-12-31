// AppController_FieldIconPath.cpp — field-icon asset-path resolver extracted from
// AppController.cpp (behavior-preserving TU split, plan
// docs/plans/appcontroller-clusters-followup.md). The method DECLARATION stays in
// AppController.h; only the definitions live here. Which paths are allowed is
// decided by FieldIconPathConfine.h. This TU never touches the pImpl, so it does not need the
// companion-TU subsystem superset.
// clang-format off
// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=behavior-preserving TU split of AppController.cpp, a companion TU defining the AppController field-icon path resolver needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
// clang-format on

#include "ConfigManager.h"
#include "FieldIconPathConfine.h"
#include "LuaImagePathPolicyPure.h"
#include "TunableLimits.h"
#include "StringUtil.h"

#include <ghc/filesystem.hpp>

#include <cstddef>
#include <functional>
#include <string>
#include <system_error>

std::string AppController::ResolveFieldIconAssetPath(const std::string& pathOrUrl) const {
    const auto cached = fieldIconAssetPathCache_.find(pathOrUrl);
    if (cached != fieldIconAssetPathCache_.end()) {
        return cached->second;
    }
    const std::string path = TrimCopyAsciiWhitespace(pathOrUrl);
    if (path.empty() || LuaImagePathPolicyPure::IsHttpUrl(path.c_str())) {
        return std::string();
    }
    const std::string resolved =
        smatchet::icon_path::ConfineIconPath(path, luaScriptsDirectory_, ConfigManager::GetRuntimeAssetDirectory());
    if (luaScriptsDirectory_.empty()) {
        return resolved; // not settled yet: a refusal now may be a file later
    }
    // User-tunable cap (limits::Get().FieldIconPathCacheMax, default 256), read once per miss.
    if (fieldIconAssetPathCache_.size() >= static_cast<std::size_t>(smatchet::limits::Get().FieldIconPathCacheMax)) {
        fieldIconAssetPathCache_.clear();
    }
    fieldIconAssetPathCache_.emplace(pathOrUrl, resolved);
    return resolved;
}

std::function<std::string(const std::string&)> AppController::FieldIconDiskCheck() const {
    const std::string scripts = luaScriptsDirectory_;
    const std::string assets = ConfigManager::GetRuntimeAssetDirectory();
    return [scripts, assets](const std::string& path) {
        return smatchet::icon_path::RealPathInside(path, scripts, assets, [](const std::string& existing) {
            std::error_code ec;
            const ghc::filesystem::path real = ghc::filesystem::weakly_canonical(ghc::filesystem::path(existing), ec);
            return ec ? std::string() : real.string();
        });
    };
}
