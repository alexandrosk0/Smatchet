#pragma once

#include "ConfigManager.h"

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace smatchet {

/// The saved views as this process has them, beside the file that several instances share (DAT-07). Views owns the one
/// session of a process, and every copy of its views that it queues for a save refers to it.
class SavedViewsSession {
  public:
    using Backends = std::unordered_map<std::string, ViewWorkspaceState>;

    explicit SavedViewsSession(const Backends& loaded) : stored_(loaded) {}
    SavedViewsSession(const SavedViewsSession&) = delete;
    SavedViewsSession& operator=(const SavedViewsSession&) = delete;

    /// Makes `views` what the rest of this process reads. Any thread.
    void Publish(const Backends& views);
    /// The published views of one backend. False when it has none. Any thread.
    bool Find(const std::string& backend, ViewWorkspaceState& out) const;

    /// The file to write for `mine`: what this process changed since its last save, and `file` for the rest. This and
    /// NoteStored are for the writer, one at a time.
    PersistentViewsFile Merge(const PersistentViewsFile& mine, const PersistentViewsFile& file);
    /// The merge of `mine` is in the file.
    void NoteStored(const PersistentViewsFile& mine) { stored_ = mine.Backends; }

    /// The session of the running UI for the views file at `path`, as long as its owner lives. Null without one.
    static std::shared_ptr<SavedViewsSession> Current(const std::string& path);
    static void SetCurrent(const std::string& path, const std::shared_ptr<SavedViewsSession>& session);

  private:
    using IdMap = std::unordered_map<std::string, std::string>;

    mutable std::mutex mutex_; // guards published_
    std::shared_ptr<const Backends> published_;
    Backends stored_; // as loaded or last saved, with this process's ids
    /// Per backend: a view of this process whose id another instance's view has in the file, and its id there.
    std::unordered_map<std::string, IdMap> fileIds_;
};

} // namespace smatchet
