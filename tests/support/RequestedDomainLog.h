#ifndef SMATCHET_TESTS_REQUESTED_DOMAIN_LOG_H
#define SMATCHET_TESTS_REQUESTED_DOMAIN_LOG_H

// Process-wide record of the tracker domain each FakeTrackerClient call was made against, in call
// order. The fake records from whichever thread runs the call (sync workers, post workers); tests
// Reset() before the step under test and assert on a Snapshot() taken on the test thread, so a test
// can prove that no request reached a host before the user agreed to it.

#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace smatchet_tests {

class RequestedDomainLog {
  public:
    static void Reset() {
        State& s = Instance();
        std::lock_guard<std::mutex> lock(s.Mutex);
        s.Domains.clear();
    }
    static void Record(const std::string& domain) {
        State& s = Instance();
        std::lock_guard<std::mutex> lock(s.Mutex);
        s.Domains.push_back(domain);
    }
    static std::vector<std::string> Snapshot() {
        State& s = Instance();
        std::lock_guard<std::mutex> lock(s.Mutex);
        return s.Domains;
    }

  private:
    struct State {
        std::mutex Mutex;
        std::vector<std::string> Domains;
    };
    static State& Instance() {
        static State state;
        return state;
    }
};

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_REQUESTED_DOMAIN_LOG_H
