#ifndef SMATCHET_JIRA_BULK_TASK_MEMORY_H
#define SMATCHET_JIRA_BULK_TASK_MEMORY_H

#include <chrono>
#include <cstddef>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace smatchet {
namespace jira {

/// Jira bulk edits that are being sent or may still be running. Jira can reach an issue minutes after the request, so a
/// later edit of the same cell would be overwritten without notice; whoever writes such a cell asks for the task's
/// status first. One per process, because each pane has its own JiraClient. Any thread. Not saved: a restart forgets
/// it.
class JiraBulkTaskMemory {
  public:
    typedef std::chrono::steady_clock Clock;

    /// An entry this old is dropped. No task of 200 issues runs that long, and a status that can no longer be read
    /// must not hold a cell back until the restart.
    static std::chrono::minutes MaxAge() { return std::chrono::minutes(30); }

    /// How long the answer "still running" is used again. Every waiting row of the offline queue asks on every pass.
    static std::chrono::seconds AskAgainAfter() { return std::chrono::seconds(2); }

    static JiraBulkTaskMemory& Instance();

    /// `issues` holds the ids and the keys; their case does not matter. `siteKey` names the site.
    void Remember(const std::string& siteKey, const std::string& taskId, const std::string& fieldId,
                  const std::unordered_set<std::string>& issues, Clock::time_point now = Clock::now());
    void Forget(const std::string& siteKey, const std::string& taskId);
    /// Gives an entry another name, issues and end. It keeps its place, so whoever came later still waits for it.
    void Replace(const std::string& siteKey, const std::string& taskId, const std::string& newTaskId,
                 const std::unordered_set<std::string>& issues, Clock::time_point until);
    /// The tasks that may still write this field of this issue, in the order in which they were remembered.
    std::vector<std::string> TasksFor(const std::string& siteKey, const std::string& fieldId, const std::string& issue,
                                      Clock::time_point now = Clock::now());
    /// The same, up to the entry `ownTaskId`: of two bulk edits that start at the same time, only the later one waits.
    std::vector<std::string> TasksBefore(const std::string& siteKey, const std::string& fieldId,
                                         const std::string& issue, const std::string& ownTaskId,
                                         Clock::time_point now = Clock::now());
    void NoteStillRunning(const std::string& siteKey, const std::string& taskId, Clock::time_point now = Clock::now());
    /// True for AskAgainAfter() from NoteStillRunning.
    bool WasJustRunning(const std::string& siteKey, const std::string& taskId,
                        Clock::time_point now = Clock::now()) const;
    std::size_t Size() const;

  private:
    struct Task {
        std::string SiteKey;
        std::string TaskId;
        std::string FieldId;
        std::unordered_set<std::string> Issues;
        Clock::time_point Until;
        Clock::time_point AskAgain; ///< when its status is worth asking for again
    };

    mutable std::mutex mutex_;
    std::vector<Task> tasks_;
};

} // namespace jira
} // namespace smatchet

#endif // SMATCHET_JIRA_BULK_TASK_MEMORY_H
