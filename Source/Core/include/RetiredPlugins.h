#pragma once

// RetiredPlugins: plugins the user turned off or replaced while the app keeps running.
//
// OnStop joins the plugin's workers. On the UI thread that wait never ends when a worker is itself waiting for the UI
// thread (an MCP tool call inside RunOnUiThread), and lasts as long as a download in the other cases (#3031). So the UI
// thread only calls BeginStop, and a thread per retired plugin runs OnStop while frames keep running.
//
// UI thread only, the destructor included. The plugins hold the AppController, so JoinAll must run before it is
// destroyed, and after AppController::BeginClosing, which releases workers that wait for the UI thread.

#include "IPlugin.h"
#include "Logger.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

class RetiredPlugins {
  public:
    RetiredPlugins() = default;
    ~RetiredPlugins() { JoinAll(); }
    RetiredPlugins(const RetiredPlugins&) = delete;
    RetiredPlugins& operator=(const RetiredPlugins&) = delete;

    /// Begins `plugin`'s stop and returns without waiting for its work in flight.
    void Retire(std::unique_ptr<IPlugin> plugin) {
        Reap();
        if (!plugin) {
            return;
        }
        Guarded("BeginStop", [&plugin]() { plugin->BeginStop(); });
        entries_.push_back(std::make_unique<Entry>());
        Entry* const entry = entries_.back().get();
        entry->Plugin = std::move(plugin);
        try {
            entry->Joiner = std::thread([entry]() {
                Guarded("OnStop", [entry]() { entry->Plugin->OnStop(); });
                entry->Stopped.store(true);
            });
        } catch (const std::exception& ex) {
            // Kept: it takes no new work any more, and JoinAll stops it at exit.
            LOG_WARN("RetiredPlugins: no thread to stop a plugin (%s); it is stopped at exit", ex.what());
        }
    }

    /// Destroys the plugins whose stop has finished. Never waits.
    void Reap() {
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                      [](const std::unique_ptr<Entry>& entry) {
                                          if (!entry->Stopped.load()) {
                                              return false;
                                          }
                                          entry->Joiner.join(); // its last statement has run
                                          return true;
                                      }),
                       entries_.end());
    }

    /// Waits for every stop, then destroys the plugins.
    void JoinAll() {
        for (const std::unique_ptr<Entry>& entry : entries_) {
            if (entry->Joiner.joinable()) {
                entry->Joiner.join();
            } else {
                Guarded("OnStop", [&entry]() { entry->Plugin->OnStop(); });
            }
        }
        entries_.clear();
    }

  private:
    struct Entry {
        std::unique_ptr<IPlugin> Plugin;
        std::thread Joiner;
        std::atomic<bool> Stopped{false};
    };

    template <typename Fn> static void Guarded(const char* what, const Fn& fn) {
        try {
            fn();
        } catch (const std::exception& ex) {
            LOG_ERROR("RetiredPlugins: %s threw: %s", what, ex.what());
        } catch (...) {
            LOG_ERROR("RetiredPlugins: %s threw a non-std exception", what);
        }
    }

    std::vector<std::unique_ptr<Entry>> entries_; ///< boxed: a joiner holds its entry's address
};
