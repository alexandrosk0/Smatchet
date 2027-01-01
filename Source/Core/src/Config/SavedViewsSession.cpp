#include "Config/SavedViewsSession.h"

#include "Logger.h"

#include <algorithm>
#include <cstddef>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

using ViewIndex = std::unordered_map<std::string, const ViewDefinition*>;
using IdMap = std::unordered_map<std::string, std::string>;

// The first view of each id: a hand-edited file can have two under one.
ViewIndex IndexOf(const std::vector<ViewDefinition>& views) {
    ViewIndex index;
    index.reserve(views.size());
    for (const ViewDefinition& view : views) {
        index.emplace(view.Id, &view);
    }
    return index;
}

const ViewDefinition* At(const ViewIndex& index, const std::string& id) {
    const auto it = index.find(id);
    return it != index.end() ? it->second : nullptr;
}

bool IsSame(const ViewDefinition* a, const ViewDefinition* b) {
    return a == nullptr || b == nullptr ? a == b : *a == *b;
}

void UseFileIds(const IdMap& fileIds, ViewWorkspaceState& ws) {
    const auto apply = [&fileIds](std::string& id) {
        const auto it = fileIds.find(id);
        if (it != fileIds.end()) {
            id = it->second;
        }
    };
    apply(ws.ActiveViewId);
    for (ViewDefinition& view : ws.Views) {
        apply(view.Id);
    }
}

// Two instances that each add a "New View" give it the same id. The one that saves second stores its view under another
// id from then on, so that neither changes or deletes the other's.
void NameNewViewsApart(const ViewWorkspaceState& stored, const ViewWorkspaceState& file, const ViewWorkspaceState& mine,
                       IdMap& fileIds) {
    const ViewIndex known = IndexOf(stored.Views);
    const auto idInFile = [&fileIds](const std::string& id) {
        const auto named = fileIds.find(id);
        return named != fileIds.end() ? named->second : id;
    };
    std::unordered_set<std::string> used; // by other views
    for (const ViewDefinition& view : file.Views) {
        used.insert(view.Id);
    }
    for (const ViewDefinition& view : stored.Views) {
        used.insert(idInFile(view.Id));
    }
    std::unordered_set<std::string> taken = used; // also by a name this process may still give or has given
    for (const ViewDefinition& view : mine.Views) {
        taken.insert(view.Id);
    }
    for (const auto& kv : fileIds) {
        taken.insert(kv.second);
    }
    for (const ViewDefinition& view : mine.Views) {
        if (At(known, view.Id) != nullptr || used.insert(idInFile(view.Id)).second) {
            continue;
        }
        std::size_t suffix = 2;
        std::string apart;
        do {
            apart = view.Id + "_" + std::to_string(suffix++);
        } while (!taken.insert(apart).second);
        LOG_INFO("SavedViewsSession: the file has another view '%s'; this one is stored as '%s'", view.Id.c_str(),
                 apart.c_str());
        fileIds[view.Id] = apart;
    }
}

bool IsDefaultView(const ViewDefinition& view) { // MakeDefaultViewWorkspaceForBackend
    return view.Id == "default_view" || view.Id == "plane_default_view" || view.Id == "github_default_view" ||
           view.Id == "linear_default_view";
}

// Whether the file was lost and begun again: not one of the views the user made is left in it. The same is true after
// another instance deleted the last of them, and then they come back. That is better than to lose them all.
bool IsBegunAgain(const ViewWorkspaceState& stored, const ViewIndex& file) {
    bool hadOwn = false;
    for (const ViewDefinition& view : stored.Views) {
        if (!IsDefaultView(view)) {
            if (file.count(view.Id) != 0) {
                return false;
            }
            hadOwn = true;
        }
    }
    return hadOwn;
}

// `mine` with the file's version of each view, and of the active one, that is the same as in `stored`. All three have
// the file's ids.
ViewWorkspaceState MergeBackend(const ViewWorkspaceState& stored, const ViewWorkspaceState& file,
                                ViewWorkspaceState mine) {
    const bool isOnlyOurs = file.Views == stored.Views && file.ActiveViewId == stored.ActiveViewId;
    if (isOnlyOurs || file.Views.empty()) { // none: a lost or damaged file
        return mine;
    }
    const ViewIndex known = IndexOf(stored.Views);
    const ViewIndex theirs = IndexOf(file.Views);
    const ViewIndex ours = IndexOf(mine.Views);
    const bool isBegunAgain = IsBegunAgain(stored, theirs);
    const auto isKeptFromFile = [&](const ViewDefinition& view) {
        const ViewDefinition* const own = At(ours, view.Id);
        const bool isSecondOfItsId = At(theirs, view.Id) != &view;
        return isSecondOfItsId || IsSame(At(known, view.Id), own);
    };

    ViewWorkspaceState merged;
    merged.ToolbarAppend = std::move(mine.ToolbarAppend);
    for (const ViewDefinition& view : file.Views) {
        const ViewDefinition* const own = At(ours, view.Id);
        if (isKeptFromFile(view)) {
            merged.Views.push_back(view);
        } else if (own != nullptr) {
            merged.Views.push_back(*own);
        } // else deleted here
    }
    for (const ViewDefinition& view : mine.Views) {
        if (theirs.count(view.Id) == 0 && (isBegunAgain || !IsSame(At(known, view.Id), &view))) {
            merged.Views.push_back(view);
        } // else deleted by the other instance
    }
    if (merged.Views.empty()) { // each instance deleted what the other one kept
        merged.Views = mine.Views;
    }
    const ViewIndex result = IndexOf(merged.Views);
    const bool isSwitchedHere = mine.ActiveViewId != stored.ActiveViewId;
    merged.ActiveViewId = isSwitchedHere && result.count(mine.ActiveViewId) != 0 ? mine.ActiveViewId
                          : result.count(file.ActiveViewId) != 0                 ? file.ActiveViewId
                                                                                 : merged.Views.front().Id;
    return merged;
}

struct CurrentSession {
    std::mutex Mutex;
    std::string Path;
    std::weak_ptr<smatchet::SavedViewsSession> Session;
};

CurrentSession& TheCurrent() {
    static CurrentSession current;
    return current;
}

} // namespace

namespace smatchet {

void SavedViewsSession::Publish(const Backends& views) {
    std::shared_ptr<const Backends> next = std::make_shared<const Backends>(views);
    std::lock_guard<std::mutex> lock(mutex_);
    published_.swap(next); // the old one is freed after the lock
}

bool SavedViewsSession::Find(const std::string& backend, ViewWorkspaceState& out) const {
    std::shared_ptr<const Backends> views;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        views = published_;
    }
    if (views == nullptr) {
        return false;
    }
    const auto it = views->find(backend);
    if (it == views->end() || it->second.Views.empty()) {
        return false;
    }
    out = it->second;
    return true;
}

PersistentViewsFile SavedViewsSession::Merge(const PersistentViewsFile& mine, const PersistentViewsFile& file) {
    PersistentViewsFile result = mine;
    for (auto& kv : result.Backends) {
        const auto theirs = file.Backends.find(kv.first);
        IdMap& fileIds = fileIds_[kv.first];
        ViewWorkspaceState stored = stored_[kv.first];
        if (stored.Views.empty()) { // a default made since the load is not a view the user added
            const auto made = mine.Defaults.find(kv.first);
            stored = made != mine.Defaults.end() ? made->second : stored;
        }
        NameNewViewsApart(stored, theirs != file.Backends.end() ? theirs->second : ViewWorkspaceState(), kv.second,
                          fileIds);
        UseFileIds(fileIds, stored);
        UseFileIds(fileIds, kv.second);
        if (theirs != file.Backends.end()) {
            kv.second = MergeBackend(stored, theirs->second, std::move(kv.second));
        }
    }
    return result;
}

std::shared_ptr<SavedViewsSession> SavedViewsSession::Current(const std::string& path) {
    CurrentSession& current = TheCurrent();
    std::lock_guard<std::mutex> lock(current.Mutex);
    return current.Path == path ? current.Session.lock() : nullptr;
}

void SavedViewsSession::SetCurrent(const std::string& path, const std::shared_ptr<SavedViewsSession>& session) {
    CurrentSession& current = TheCurrent();
    std::lock_guard<std::mutex> lock(current.Mutex);
    current.Path = path;
    current.Session = session;
}

} // namespace smatchet
