#ifndef SMATCHET_TESTS_JIRA_CATALOG_HTTP_FIXTURE_H
#define SMATCHET_TESTS_JIRA_CATALOG_HTTP_FIXTURE_H

// Slice 0 WS2 of docs/plans/multi-grid-tabs.md — real catalog-BUILD fixture.
// Closes the test.md P2 (2026-06-01): `JiraFakeTrackerFixture` injects a pre-built
// `TrackerFieldCatalogResult` and bypasses the live `FetchFieldCatalog` assembly, so
// the whole enrichment + classification pipeline (the "components rendered
// as text" bug class) was fixture-invisible. This fixture spins an in-process
// `httplib::Server` on a loopback ephemeral port with scripted Jira REST JSON
// bodies, so a real `JiraClient` driven at `http://127.0.0.1:<port>` exercises the
// production catalog-build path end-to-end over real cpr HTTP:
//   FetchAndParseFieldList → EnrichGlobalCatalogFields → EnrichFromCreateMeta
//   (+ MergeProjectComponentsFromEndpoint paging) → EnrichIssueTypeFromProject →
//   SortComponentCatalog / family re-classification.
//
// Usage:
//   JiraCatalogHttpFixture fx;
//   fx.ScriptJson("/rest/api/3/field", fieldsArray);
//   JiraClient client;
//   client.FetchFieldCatalog(fx.Config(), "BLU", fields, components, meta, error);
// Unscripted routes return 404 (the production code logs WARN and degrades, which
// is itself part of the characterized behaviour).

#include "ConfigManager.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

class JiraCatalogHttpFixture {
  public:
    /// Handler signature for dynamic routes (paged endpoints that branch on
    /// query params). Receives the request, returns the JSON body to serve.
    typedef std::function<nlohmann::json(const httplib::Request&)> JsonHandler;

    JiraCatalogHttpFixture() {
        // All five verbs route through Dispatch; routes are keyed on "<METHOD> <path>" so a POST to
        // a comment endpoint can be scripted to 5xx while a GET to the same-ish path serves JSON.
        server_.Get(".*", [this](const httplib::Request& req, httplib::Response& res) { Dispatch(req, res); });
        server_.Post(".*", [this](const httplib::Request& req, httplib::Response& res) { Dispatch(req, res); });
        server_.Put(".*", [this](const httplib::Request& req, httplib::Response& res) { Dispatch(req, res); });
        server_.Patch(".*", [this](const httplib::Request& req, httplib::Response& res) { Dispatch(req, res); });
        server_.Delete(".*", [this](const httplib::Request& req, httplib::Response& res) { Dispatch(req, res); });
        port_ = server_.bind_to_any_port("127.0.0.1");
        serverThread_ = std::thread([this]() { server_.listen_after_bind(); });
        server_.wait_until_ready();
    }

    /// Refuse every further connection. A handler may call it: its own answer still goes out.
    void StopListening() { server_.stop(); }

    ~JiraCatalogHttpFixture() {
        StopListening();
        if (serverThread_.joinable()) {
            serverThread_.join();
        }
    }

    JiraCatalogHttpFixture(const JiraCatalogHttpFixture&) = delete;
    JiraCatalogHttpFixture& operator=(const JiraCatalogHttpFixture&) = delete;

    /// Serve a fixed JSON body (HTTP 200) for an exact "<method> <path>" (query
    /// string excluded — Jira paging params are ignored by fixed routes). `method`
    /// defaults to "GET" so existing GET-only callers stay source-compatible.
    void ScriptJson(const std::string& path, const nlohmann::json& body, const std::string& method = "GET") {
        std::lock_guard<std::mutex> lock(mutex_);
        fixedRoutes_[RouteKey(method, path)] = body.dump();
    }

    /// Serve a scripted handler for an exact "<method> <path>" — used by paged
    /// endpoints that need to branch on `startAt` etc.
    void ScriptHandler(const std::string& path, JsonHandler handler, const std::string& method = "GET") {
        std::lock_guard<std::mutex> lock(mutex_);
        dynamicRoutes_[RouteKey(method, path)] = std::move(handler);
    }

    /// Force an HTTP status (with an empty JSON-object body) for an exact "<method> <path>".
    void ScriptStatus(const std::string& path, int status, const std::string& method = "GET") {
        std::lock_guard<std::mutex> lock(mutex_);
        statusRoutes_[RouteKey(method, path)] = status;
    }

    /// Serve an exact status + raw body + content type for "<method> <path>" — for
    /// response-classification tests that need non-JSON bodies (HTML error pages,
    /// truncated/invalid JSON, empty 200s), a non-200 status with a JSON detail body, or a
    /// response header, which ScriptJson/ScriptStatus cannot express. Wins over every other route kind.
    void ScriptRaw(const std::string& path, int status, const std::string& body, const std::string& contentType,
                   const std::string& method = "GET", const httplib::Headers& headers = httplib::Headers()) {
        std::lock_guard<std::mutex> lock(mutex_);
        rawRoutes_[RouteKey(method, path)] = RawRoute{status, body, contentType, headers};
    }

    /// Called with every request the server receives, scripted or not, before it is answered. Runs on the
    /// server thread, one call at a time: the observer makes no doctest assertion and must not call
    /// SetRequestObserver itself. For tests that record what a client sends (the request-shape contract
    /// snapshots) instead of scripting one route at a time.
    ///
    /// SetRequestObserver returns only when no call of the previous observer is running, so after
    /// SetRequestObserver(nullptr) nothing the previous observer captured is used again. Prefer
    /// ScopedRequestObserver, which does that on every way out of a scope.
    typedef std::function<void(const httplib::Request&)> RequestObserver;
    void SetRequestObserver(RequestObserver observer) {
        std::lock_guard<std::mutex> lock(observerMutex_);
        observer_ = std::move(observer);
    }

    /// Installs an observer for a scope and removes it on exit, an exit by exception included. Declare it
    /// after everything the observer captures by reference, so it is destroyed, and the observer gone, first.
    class ScopedRequestObserver {
      public:
        ScopedRequestObserver(JiraCatalogHttpFixture& fixture, RequestObserver observer) : fixture_(fixture) {
            fixture_.SetRequestObserver(std::move(observer));
        }
        ~ScopedRequestObserver() { fixture_.SetRequestObserver(nullptr); }
        ScopedRequestObserver(const ScopedRequestObserver&) = delete;
        ScopedRequestObserver& operator=(const ScopedRequestObserver&) = delete;

      private:
        JiraCatalogHttpFixture& fixture_;
    };

    /// Answers every route no Script* call covers with HTTP 200 and this handler's JSON, in place of the 404.
    /// Lets a multi-request operation run on past its first request when the test scripts none of its routes.
    void SetFallbackHandler(JsonHandler handler) {
        std::lock_guard<std::mutex> lock(mutex_);
        fallback_ = std::move(handler);
    }

    /// Answers a request with this handler's status and "{}", before any scripted route; 0 leaves it to the routes. For
    /// paths a test cannot know in advance. Runs on the server thread.
    typedef std::function<int(const httplib::Request&)> StatusHandler;
    void SetStatusHandler(StatusHandler handler) {
        std::lock_guard<std::mutex> lock(mutex_);
        statusHandler_ = std::move(handler);
    }

    /// Answer `status` with a Content-Length larger than `partialBody`, send only `partialBody` and close the
    /// connection: a reply cut off inside its body. Wins over every other route kind; after `times`
    /// requests (0 = always) the other routes answer again.
    void ScriptCutOff(const std::string& path, int status, const std::string& partialBody,
                      const std::string& method = "GET", int times = 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        RawRoute route(status, partialBody, "application/json", httplib::Headers());
        route.CutOff = true;
        route.TimesLeft = times;
        rawRoutes_[RouteKey(method, path)] = std::move(route);
    }

    /// Number of requests whose path matched exactly, summed across all verbs.
    /// Counts every hit, scripted or not.
    int RequestCount(const std::string& path) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::map<std::string, int>::const_iterator it = requestCounts_.find(path);
        return it == requestCounts_.end() ? 0 : it->second;
    }

    /// A TrackerConfig pointed at the loopback server with dummy credentials
    /// (EnsureTrackerAuthConfig only requires Domain + ApiToken to be non-empty).
    TrackerConfig Config() const {
        TrackerConfig cfg;
        cfg.Domain = "http://127.0.0.1:" + std::to_string(port_);
        cfg.Email = "fixture@test.invalid";
        cfg.ApiToken = "fixture-token";
        cfg.TrackerType = "Jira";
        return cfg;
    }

    int Port() const { return port_; }

  private:
    static std::string RouteKey(const std::string& method, const std::string& path) { return method + " " + path; }

    void Dispatch(const httplib::Request& req, httplib::Response& res) {
        // Copy handler state under the lock, run the (possibly slow) handler outside it.
        const std::string key = RouteKey(req.method, req.path);
        JsonHandler handler;
        JsonHandler fallback;
        StatusHandler statusHandler;
        std::string fixedBody;
        bool haveFixed = false;
        int forcedStatus = 0;
        RawRoute raw;
        bool haveRaw = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++requestCounts_[req.path];
            fallback = fallback_;
            statusHandler = statusHandler_;
            const std::map<std::string, RawRoute>::iterator rIt = rawRoutes_.find(key);
            if (rIt != rawRoutes_.end()) {
                raw = rIt->second;
                haveRaw = true;
                if (rIt->second.TimesLeft > 0 && --rIt->second.TimesLeft == 0) {
                    rawRoutes_.erase(rIt);
                }
            }
            const std::map<std::string, int>::const_iterator sIt = statusRoutes_.find(key);
            if (sIt != statusRoutes_.end()) {
                forcedStatus = sIt->second;
            }
            const std::map<std::string, JsonHandler>::const_iterator dIt = dynamicRoutes_.find(key);
            if (dIt != dynamicRoutes_.end()) {
                handler = dIt->second;
            }
            const std::map<std::string, std::string>::const_iterator fIt = fixedRoutes_.find(key);
            if (fIt != fixedRoutes_.end()) {
                fixedBody = fIt->second;
                haveFixed = true;
            }
        }
        {
            // Held across the call, so SetRequestObserver waits for a call that is under way.
            std::lock_guard<std::mutex> observing(observerMutex_);
            if (observer_) {
                observer_(req);
            }
        }
        const int chosenStatus = statusHandler ? statusHandler(req) : 0;
        if (chosenStatus != 0) {
            res.status = chosenStatus;
            res.set_content("{}", "application/json");
            return;
        }
        if (haveRaw) {
            res.status = raw.Status;
            if (raw.CutOff) {
                const std::string part = raw.Body;
                res.set_content_provider(part.size() + 1000, raw.ContentType.c_str(),
                                         [part](std::size_t offset, std::size_t, httplib::DataSink& sink) {
                                             if (offset == 0) {
                                                 sink.write(part.data(), part.size());
                                                 return true;
                                             }
                                             return false; // httplib closes the connection
                                         });
                return;
            }
            res.set_content(raw.Body, raw.ContentType);
            for (const auto& header : raw.Headers) {
                res.set_header(header.first, header.second);
            }
            return;
        }
        if (forcedStatus != 0) {
            res.status = forcedStatus;
            res.set_content("{}", "application/json");
            return;
        }
        if (handler) {
            res.status = 200;
            res.set_content(handler(req).dump(), "application/json");
            return;
        }
        if (haveFixed) {
            res.status = 200;
            res.set_content(fixedBody, "application/json");
            return;
        }
        if (fallback) {
            res.status = 200;
            res.set_content(fallback(req).dump(), "application/json");
            return;
        }
        res.status = 404;
        res.set_content("{}", "application/json");
    }

    struct RawRoute {
        RawRoute() = default;
        RawRoute(int status, std::string body, std::string contentType, httplib::Headers headers)
            : Status(status), Body(std::move(body)), ContentType(std::move(contentType)), Headers(std::move(headers)) {}
        int Status = 200;
        std::string Body;
        std::string ContentType;
        httplib::Headers Headers;
        bool CutOff = false;
        int TimesLeft = 0; // 0 = no limit
    };

    httplib::Server server_;
    std::thread serverThread_;
    int port_ = 0;

    mutable std::mutex mutex_;
    std::map<std::string, std::string> fixedRoutes_;
    std::map<std::string, JsonHandler> dynamicRoutes_;
    std::map<std::string, int> statusRoutes_;
    std::map<std::string, RawRoute> rawRoutes_;
    std::map<std::string, int> requestCounts_;
    std::mutex observerMutex_; // guards observer_ and every call of it; never taken with mutex_ held
    RequestObserver observer_;
    JsonHandler fallback_;
    StatusHandler statusHandler_;
};

#endif // SMATCHET_TESTS_JIRA_CATALOG_HTTP_FIXTURE_H
