#include "JiraBulkTaskMemory.h"

#include "StringUtil.h"

#include <algorithm>
#include <utility>

namespace smatchet {
namespace jira {

namespace {

// Jira takes a key in any case, and an edit from a command passes it on as it was typed.
std::unordered_set<std::string> InOneCase(const std::unordered_set<std::string>& issues) {
    std::unordered_set<std::string> out;
    for (const std::string& issue : issues) {
        out.insert(ToLowerAsciiCopy(issue));
    }
    return out;
}

} // namespace

JiraBulkTaskMemory& JiraBulkTaskMemory::Instance() {
    static JiraBulkTaskMemory memory;
    return memory;
}

void JiraBulkTaskMemory::Remember(const std::string& siteKey, const std::string& taskId, const std::string& fieldId,
                                  const std::unordered_set<std::string>& issues, Clock::time_point now) {
    Task task;
    task.SiteKey = siteKey;
    task.TaskId = taskId;
    task.FieldId = fieldId;
    task.Issues = InOneCase(issues);
    task.Until = now + MaxAge();
    task.AskAgain = now;
    std::lock_guard<std::mutex> lock(mutex_);
    tasks_.push_back(std::move(task));
}

void JiraBulkTaskMemory::Forget(const std::string& siteKey, const std::string& taskId) {
    std::lock_guard<std::mutex> lock(mutex_);
    tasks_.erase(std::remove_if(tasks_.begin(), tasks_.end(),
                                [&](const Task& task) { return task.SiteKey == siteKey && task.TaskId == taskId; }),
                 tasks_.end());
}

void JiraBulkTaskMemory::Replace(const std::string& siteKey, const std::string& taskId, const std::string& newTaskId,
                                 const std::unordered_set<std::string>& issues, Clock::time_point until) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (Task& task : tasks_) {
        if (task.SiteKey == siteKey && task.TaskId == taskId) {
            task.TaskId = newTaskId;
            task.Issues = InOneCase(issues);
            task.Until = until;
        }
    }
}

std::vector<std::string> JiraBulkTaskMemory::TasksFor(const std::string& siteKey, const std::string& fieldId,
                                                      const std::string& issue, Clock::time_point now) {
    return TasksBefore(siteKey, fieldId, issue, std::string(), now);
}

std::vector<std::string> JiraBulkTaskMemory::TasksBefore(const std::string& siteKey, const std::string& fieldId,
                                                         const std::string& issue, const std::string& ownTaskId,
                                                         Clock::time_point now) {
    std::vector<std::string> found;
    const std::string wanted = ToLowerAsciiCopy(issue);
    std::lock_guard<std::mutex> lock(mutex_);
    tasks_.erase(std::remove_if(tasks_.begin(), tasks_.end(), [&](const Task& task) { return now >= task.Until; }),
                 tasks_.end());
    for (const Task& task : tasks_) {
        if (task.SiteKey == siteKey && task.TaskId == ownTaskId) {
            break;
        }
        if (task.SiteKey == siteKey && task.FieldId == fieldId && task.Issues.count(wanted) != 0) {
            found.push_back(task.TaskId);
        }
    }
    return found;
}

void JiraBulkTaskMemory::NoteStillRunning(const std::string& siteKey, const std::string& taskId,
                                          Clock::time_point now) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (Task& task : tasks_) {
        if (task.SiteKey == siteKey && task.TaskId == taskId) {
            task.AskAgain = now + AskAgainAfter();
        }
    }
}

bool JiraBulkTaskMemory::WasJustRunning(const std::string& siteKey, const std::string& taskId,
                                        Clock::time_point now) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::any_of(tasks_.begin(), tasks_.end(), [&](const Task& task) {
        return task.SiteKey == siteKey && task.TaskId == taskId && now < task.AskAgain;
    });
}

std::size_t JiraBulkTaskMemory::Size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return tasks_.size();
}

} // namespace jira
} // namespace smatchet
