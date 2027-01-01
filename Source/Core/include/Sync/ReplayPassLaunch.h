#pragma once

#include "Persistence/FieldEditAuditSource.h"

#include <utility>

namespace smatchet {
namespace sync {

/// Starts `pass`, which sends queued writes, on a worker of `deps`. Its writes are audited as the replay's, whichever
/// caller's tick started it.
template <typename Deps, typename Pass> void LaunchReplayPass(Deps& deps, Pass pass) {
    deps.LaunchBackgroundTask([pass = std::move(pass)]() {
        const FieldEditAuditSource::ScopedOverride attribution(FieldEditAuditSource::kReplay);
        pass();
    });
}

} // namespace sync
} // namespace smatchet
