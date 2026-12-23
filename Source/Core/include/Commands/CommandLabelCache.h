#ifndef SMATCHET_COMMANDS_COMMAND_LABEL_CACHE_H
#define SMATCHET_COMMANDS_COMMAND_LABEL_CACHE_H

#include "Commands/CommandRegistry.h"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace smatchet {
namespace cmd {

/// Human labels for command ids, for a surface that draws many of them every frame. The registry lock is
/// taken once per id and again only after the registry changed, not once per row per frame.
/// Not thread-safe: one instance per drawing surface, used from the UI thread.
class CommandLabelCache {
  public:
    /// The Summary (verb-first one-liner) of the command `commandId` names, or `commandId` itself when the
    /// registry does not know it (pseudo-bindings such as "ui.command_palette") or its Summary is empty.
    /// The reference is valid until the next call.
    const std::string& Label(const CommandRegistry& registry, const std::string& commandId) {
        // Read before the lookup: a Register landing in between is then picked up by the next call.
        const std::uint64_t revision = registry.Revision();
        if (revision != revision_) {
            labels_.clear();
            revision_ = revision;
        }
        const auto hit = labels_.find(commandId);
        if (hit != labels_.end()) {
            return hit->second;
        }
        const Command* command = registry.FindLocked(commandId);
        const bool hasSummary = command != nullptr && !command->Summary.empty();
        return labels_.emplace(commandId, hasSummary ? command->Summary : commandId).first->second;
    }

  private:
    std::unordered_map<std::string, std::string> labels_;
    std::uint64_t revision_ = 0; // No registry has revision 0.
};

} // namespace cmd
} // namespace smatchet

#endif // SMATCHET_COMMANDS_COMMAND_LABEL_CACHE_H
