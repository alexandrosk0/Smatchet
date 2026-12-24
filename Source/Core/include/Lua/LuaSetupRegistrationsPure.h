#ifndef SMATCHET_LUA_SETUP_REGISTRATIONS_PURE_H
#define SMATCHET_LUA_SETUP_REGISTRATIONS_PURE_H

// Which setup script made which registration, so a reload can drop what the script no longer makes (#3323).
// Bookkeeping only: the owner of the registries removes what EndRun returns. UI thread only, like the main
// Lua state whose bindings feed it.

#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace lua {

enum class SetupRegistrationKind {
    FieldRendererById,
    FieldRendererByName,
    IconMapById,
    IconMapByName,
    Window,
    McpTool,
    TicketAction,
    GlobalAction
};

/// (kind, key the registry stores it under).
using SetupRegistration = std::pair<SetupRegistrationKind, std::string>;

class SetupRegistrationTracker {
  public:
    /// Attributes every Note until EndRun to `script`.
    void BeginRun(const std::string& script) {
        running_ = true;
        script_ = script;
        current_.clear();
    }

    /// Ignored outside a run: a console snippet or a draw callback belongs to no setup script.
    void Note(SetupRegistrationKind kind, const std::string& key) {
        if (running_) {
            current_.emplace(kind, key);
        }
    }

    /// Ends the run and returns the script's earlier registrations it did not make again. After a failed run
    /// that is none: the script stopped somewhere, so what it left out says nothing.
    std::vector<SetupRegistration> EndRun(bool succeeded) {
        std::vector<SetupRegistration> stale;
        if (!running_) {
            return stale;
        }
        running_ = false;
        std::set<SetupRegistration>& previous = byScript_[script_];
        if (!succeeded) {
            previous.insert(current_.begin(), current_.end());
            return stale;
        }
        std::set_difference(previous.begin(), previous.end(), current_.begin(), current_.end(),
                            std::back_inserter(stale));
        previous.swap(current_);
        current_.clear();
        stale.erase(std::remove_if(stale.begin(), stale.end(),
                                   [this](const SetupRegistration& entry) { return MadeByAnyScript(entry); }),
                    stale.end());
        return stale;
    }

  private:
    bool MadeByAnyScript(const SetupRegistration& entry) const {
        return std::any_of(byScript_.begin(), byScript_.end(),
                           [&entry](const std::pair<const std::string, std::set<SetupRegistration>>& script) {
                               return script.second.count(entry) != 0;
                           });
    }

    std::map<std::string, std::set<SetupRegistration>> byScript_;
    std::set<SetupRegistration> current_;
    std::string script_;
    bool running_ = false;
};

} // namespace lua
} // namespace smatchet

#endif // SMATCHET_LUA_SETUP_REGISTRATIONS_PURE_H
