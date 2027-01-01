// ConfigManager_Panes — smatchet_panes.json persistence (multi-grid-tabs Slice 2,
// plan item 13, ADR-0018). Stores the ORDERED grid-pane identity list
// [{id,title,backendKey,viewId}] + focusedPaneId. Mirrors ConfigManager_Views.cpp:
// io-mutex + ScopedFileLock around reads/writes, AtomicWriteTextFile for the
// crash-safe write. Dock geometry deliberately does NOT live here — it rides
// ImGui's .ini. Default bootstrap derives exactly one pane from cfg.TrackerType +
// that backend's active view, so existing single-grid installs need no migration.

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"

#include "Logger.h"

#include <nlohmann/json.hpp>

#include <exception>
#include <string>
#include <utility>

namespace {

GridPaneDescriptor ParsePaneDescriptor(const nlohmann::json& paneJson) {
    GridPaneDescriptor pane;
    pane.Id = paneJson.value("id", std::string());
    pane.Title = paneJson.value("title", std::string());
    pane.BackendKey = paneJson.value("backend_key", std::string());
    pane.ViewId = paneJson.value("view_id", std::string());
    return pane;
}

nlohmann::json SerializePaneDescriptor(const GridPaneDescriptor& pane) {
    nlohmann::json paneJson;
    paneJson["id"] = pane.Id;
    paneJson["title"] = pane.Title;
    paneJson["backend_key"] = pane.BackendKey;
    paneJson["view_id"] = pane.ViewId;
    return paneJson;
}

// Throws on content it does not accept, and then leaves `disk` as it was.
void ParsePersistentPanes(const nlohmann::json& j, PersistentPanesFile& disk) {
    if (j.empty()) {
        return;
    }
    PersistentPanesFile parsed;
    parsed.Version = j.value("version", 1);
    if (parsed.Version > 1) {
        LOG_WARN("ConfigManager: the panes file has version %d (this build writes 1) — fields a newer build wrote "
                 "may be dropped on the next save",
                 parsed.Version);
    }
    parsed.FocusedPaneId = j.value("focused_pane_id", std::string());
    if (j.contains("panes") && j["panes"].is_array()) {
        for (const auto& paneJson : j["panes"]) {
            if (!paneJson.is_object()) {
                continue;
            }
            GridPaneDescriptor pane = ParsePaneDescriptor(paneJson);
            if (pane.Id.empty()) {
                continue; // id is the pane's primary key — skip malformed rows, keep the rest
            }
            parsed.Panes.push_back(std::move(pane));
        }
    }
    if (parsed.FocusedPaneId.empty() && !parsed.Panes.empty()) {
        parsed.FocusedPaneId = parsed.Panes.front().Id;
    }
    disk = std::move(parsed);
}

} // namespace

std::string ConfigManager::GetPanesPath() {
    const std::string& base = GetUserDataDirectory();
    if (base.empty()) {
        return "smatchet_panes.json";
    }
    return base + "smatchet_panes.json";
}

PersistentPanesFile ConfigManager::LoadPanesFromDisk() {
    // Bounded parse, 64 MiB read cap and its own locking: do NOT also take GetIoMutexRef() here, the
    // mutex is non-recursive.
    return smatchet::config_detail::LoadLayoutFile<PersistentPanesFile>(GetPanesPath(), ParsePersistentPanes);
}

bool ConfigManager::SavePanesToDisk(const PersistentPanesFile& disk) {
    static std::mutex panesMutex;
    const std::string panesPath = GetPanesPath();
    const smatchet::config_detail::ConfigFileTransaction held(panesMutex, panesPath);
    if (!held.Owns()) {
        smatchet::config_detail::NoteConfigWriteOutcome(false);
        return false;
    }
    if (!smatchet::config_detail::MayReplaceLayoutFile(panesPath, disk, ParsePersistentPanes)) {
        if (!disk.FromUnreadableFile) {
            smatchet::config_detail::NoteConfigWriteOutcome(false);
        }
        return false;
    }
    nlohmann::json j;
    j["version"] = 1;
    j["focused_pane_id"] = disk.FocusedPaneId;
    j["panes"] = nlohmann::json::array();
    for (const auto& pane : disk.Panes) {
        if (pane.Id.empty()) {
            continue;
        }
        j["panes"].push_back(SerializePaneDescriptor(pane));
    }
    return smatchet::config_detail::WriteLayoutFile(panesPath, j);
}

PersistentPanesFile ConfigManager::LoadPanesOrBootstrap(const TrackerConfig& cfg, bool* outBootstrapped) {
    if (outBootstrapped != nullptr) {
        *outBootstrapped = false;
    }
    try {
        PersistentPanesFile disk = LoadPanesFromDisk();
        if (!disk.Panes.empty()) {
            return disk;
        }
        // Zero-migration default: one pane bound to the configured backend's
        // active view (the bucket's default view on a fresh install; the session's Views saves that one).
        const std::string backendKey = NormalizeViewsBackendKey(cfg.TrackerType);
        PersistentViewsFile viewsFile = LoadPersistentViewsFromDisk();
        bool viewsDirty = false;
        EnsureViewBucketBootstrapped(viewsFile, backendKey, cfg, viewsDirty);
        const ViewWorkspaceState& views = viewsFile.Backends[backendKey];
        GridPaneDescriptor pane;
        pane.Id = "main";
        pane.BackendKey = backendKey;
        pane.ViewId = views.ActiveViewId;
        pane.Title = "Grid";
        for (const auto& view : views.Views) {
            if (view.Id == views.ActiveViewId) {
                pane.Title = view.Name;
                break;
            }
        }
        disk.Panes.push_back(pane);
        disk.FocusedPaneId = pane.Id;
        if (outBootstrapped != nullptr) {
            *outBootstrapped = !disk.FromUnreadableFile && !viewsFile.FromUnreadableFile;
        }
        return disk;
    } catch (const std::exception& ex) {
        LOG_ERROR("ConfigManager: LoadPanesOrBootstrap error: %s", ex.what());
    } catch (...) {
        LOG_ERROR("ConfigManager: LoadPanesOrBootstrap error (unknown)");
    }
    // Last-resort in-memory default (never an empty pane list — Pillar 3).
    PersistentPanesFile fallback;
    GridPaneDescriptor pane;
    pane.Id = "main";
    pane.BackendKey = NormalizeViewsBackendKey(cfg.TrackerType);
    pane.Title = "Grid";
    fallback.Panes.push_back(pane);
    fallback.FocusedPaneId = pane.Id;
    return fallback;
}
