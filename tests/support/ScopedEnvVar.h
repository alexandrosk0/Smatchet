#ifndef SMATCHET_TESTS_SCOPED_ENV_VAR_H
#define SMATCHET_TESTS_SCOPED_ENV_VAR_H

// ScopedEnvVars — sets or clears process environment variables for one test and puts every one of
// them back on the way out, a failed REQUIRE included. Not thread-safe (the process environment is
// not): use it in tests that own the process while they run, as the doctest rig's cases do.

#include <cstdlib>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace smatchet_tests {

class ScopedEnvVars {
  public:
    ScopedEnvVars() = default;
    ~ScopedEnvVars() {
        for (auto it = saved_.rbegin(); it != saved_.rend(); ++it) {
            Apply(it->Name, it->WasSet, it->Value);
        }
    }
    ScopedEnvVars(const ScopedEnvVars&) = delete;
    ScopedEnvVars& operator=(const ScopedEnvVars&) = delete;

    void Set(const std::string& name, const std::string& value) {
        Remember(name);
        Apply(name, true, value);
    }
    void Clear(const std::string& name) {
        Remember(name);
        Apply(name, false, std::string());
    }

  private:
    struct Saved {
        std::string Name;
        bool WasSet = false;
        std::string Value;
    };

    void Remember(const std::string& name) {
        Saved saved;
        saved.Name = name;
#if defined(_WIN32)
        char* buffer = nullptr;
        size_t length = 0;
        if (_dupenv_s(&buffer, &length, name.c_str()) == 0 && buffer != nullptr) {
            saved.WasSet = true;
            saved.Value = buffer;
        }
        std::free(buffer); // C-ABI handle: _dupenv_s allocates with malloc
#else
        const char* const current = std::getenv(name.c_str());
        if (current != nullptr) {
            saved.WasSet = true;
            saved.Value = current;
        }
#endif
        saved_.push_back(std::move(saved));
    }

    static void Apply(const std::string& name, bool set, const std::string& value) {
#if defined(_WIN32)
        // An empty value removes the variable on Windows, which is what "not set" means here.
        _putenv_s(name.c_str(), set ? value.c_str() : "");
#else
        if (set) {
            setenv(name.c_str(), value.c_str(), 1);
        } else {
            unsetenv(name.c_str());
        }
#endif
    }

    std::vector<Saved> saved_;
};

namespace scoped_env_detail {
// Every name libcurl reads a proxy from, in both spellings.
inline const char* const* ProxyNames(std::size_t& count) {
    static const char* const kProxyNames[] = {"http_proxy",  "HTTP_PROXY", "https_proxy",
                                              "HTTPS_PROXY", "all_proxy",  "ALL_PROXY"};
    count = sizeof(kProxyNames) / sizeof(kProxyNames[0]);
    return kProxyNames;
}
} // namespace scoped_env_detail

// Sends every request libcurl makes to a proxy nobody listens on, so a request to a real host fails
// at once with a transport error and never leaves the machine. Lower-case names win in libcurl, and
// a no_proxy entry would send the request around the proxy, so both spellings of each are covered.
inline void RouteAllRequestsToDeadProxy(ScopedEnvVars& scope) {
    // Port 1 on loopback: reserved (tcpmux), never bound by a test, refused at once.
    static const char* const kDeadProxy = "http://127.0.0.1:1";
    std::size_t count = 0;
    const char* const* names = scoped_env_detail::ProxyNames(count);
    for (std::size_t i = 0; i < count; ++i) {
        scope.Set(names[i], kDeadProxy);
    }
    scope.Clear("no_proxy");
    scope.Clear("NO_PROXY");
}

// The opposite, for a test that talks to a loopback stand-in: no proxy for any request.
inline void ClearProxyEnvironment(ScopedEnvVars& scope) {
    std::size_t count = 0;
    const char* const* names = scoped_env_detail::ProxyNames(count);
    for (std::size_t i = 0; i < count; ++i) {
        scope.Clear(names[i]);
    }
}

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_SCOPED_ENV_VAR_H
