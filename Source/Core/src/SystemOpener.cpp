#include "SystemOpener.h"

#include "Logger.h"

#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
// Desktop POSIX only. Android defines __linux__ but has no xdg-open, and posix_spawnp needs API 28 (the
// minimum here is 24), so an Android build takes the "no opener" branch and relies on its host handler.
#define SMATCHET_SYSTEM_OPENER_POSIX 1
#include <algorithm>
#include <atomic>
#include <mutex>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#if defined(__APPLE__)
#include <crt_externs.h> // _NSGetEnviron: macOS does not declare `environ` in <unistd.h>
#else
extern char** environ;
#endif
#endif

namespace smatchet {
namespace system_opener {

#if defined(SMATCHET_SYSTEM_OPENER_POSIX)

namespace {

// Openers started and not yet reaped. posix_spawnp does not copy the page tables the way fork() does, so
// the launch costs the calling thread little, and it reports a program that cannot be run. The children
// are reaped with WNOHANG, so nothing ever waits for a viewer and no thread is detached.
std::mutex g_childrenMutex;
std::vector<pid_t> g_children;
std::atomic<std::size_t> g_outstanding{0}; // g_children.size(), readable without the mutex

char** Environment() {
#if defined(__APPLE__)
    return *_NSGetEnviron();
#else
    return environ;
#endif
}

// The launch itself succeeded, so this is the only trace of an opener that found nothing to open the target with.
void WarnIfOpenerFailed(int status) {
    if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
        LOG_WARN("SystemOpener: the opener exited with status %d", WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
        LOG_WARN("SystemOpener: the opener was killed by signal %d", WTERMSIG(status));
    }
}

void ReapFinishedLocked() {
    g_children.erase(std::remove_if(g_children.begin(), g_children.end(),
                                    [](pid_t child) {
                                        int status = 0;
                                        // 0: still running. < 0 (ECHILD): someone else reaped it, or SIGCHLD is
                                        // ignored.
                                        const pid_t reaped = waitpid(child, &status, WNOHANG);
                                        if (reaped == child) {
                                            WarnIfOpenerFailed(status);
                                        }
                                        return reaped != 0;
                                    }),
                     g_children.end());
    g_outstanding.store(g_children.size(), std::memory_order_relaxed);
}

} // namespace

bool Launch(const char* exe, const std::string& arg) {
    if (!exe || arg.empty()) {
        return false;
    }
    std::string exeArg(exe);
    std::string openArg(arg);
    char* const argv[] = {&exeArg[0], &openArg[0], nullptr};
    std::lock_guard<std::mutex> lock(g_childrenMutex);
    ReapFinishedLocked();
    g_children.reserve(g_children.size() + 1); // a throw after the spawn would lose the child's pid
    pid_t child = -1;
    const int rc = posix_spawnp(&child, exe, nullptr, nullptr, argv, Environment());
    if (rc != 0) {
        LOG_WARN("SystemOpener: posix_spawnp(%s) failed rc=%d", exe, rc);
        return false;
    }
    g_children.push_back(child);
    g_outstanding.store(g_children.size(), std::memory_order_relaxed);
    return true;
}

void ReapFinished() {
    if (g_outstanding.load(std::memory_order_relaxed) == 0) {
        return;
    }
    // A worker holds the mutex while it spawns an opener. The frame must not wait for that: the next one reaps.
    const std::unique_lock<std::mutex> lock(g_childrenMutex, std::try_to_lock);
    if (lock.owns_lock()) {
        ReapFinishedLocked();
    }
}

std::size_t OutstandingForTest() { return g_outstanding.load(std::memory_order_relaxed); }

#else

bool Launch(const char*, const std::string&) { return false; }

void ReapFinished() {}

std::size_t OutstandingForTest() { return 0; }

#endif

} // namespace system_opener
} // namespace smatchet
