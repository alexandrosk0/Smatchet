// The activity, group and member reads of every tracker client end when their caller gives up, whenever that is: before
// the read begins or while a request runs (#3418). The server answers every path, on the loopback address.

#include "GitHubClient.h"
#include "JiraClient.h"
#include "LinearClient.h"
#include "PlaneClient.h"

#include <doctest/doctest.h>
#include <httplib.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

const std::string kPerson = "11111111-aaaa-bbbb-cccc-000000000001"; // Linear asks for its own ids
const std::string kProject = "22222222-aaaa-bbbb-cccc-000000000002";

class AnyPathServer {
  public:
    std::atomic<int> Requests{0};

    /// `onRequest` runs on the server's thread, before each answer.
    explicit AnyPathServer(std::function<void()> onRequest = nullptr) : onRequest_(std::move(onRequest)) {
        server_.set_pre_routing_handler([this](const httplib::Request&, httplib::Response& res) {
            ++Requests;
            if (onRequest_) {
                onRequest_();
            }
            res.set_content(R"({"issues":[],"results":[]})", "application/json");
            return httplib::Server::HandlerResponse::Handled;
        });
        port_ = server_.bind_to_any_port("127.0.0.1");
        REQUIRE(port_ > 0);
        thread_ = std::thread([this]() { server_.listen_after_bind(); });
        server_.wait_until_ready();
    }
    ~AnyPathServer() {
        server_.stop();
        thread_.join();
    }
    AnyPathServer(const AnyPathServer&) = delete;
    AnyPathServer& operator=(const AnyPathServer&) = delete;

    std::string Address() const { return "http://127.0.0.1:" + std::to_string(port_); }

  private:
    const std::function<void()> onRequest_;
    httplib::Server server_;
    int port_ = 0;
    std::thread thread_;
};

struct Tracker {
    std::string Name;
    std::unique_ptr<ITrackerActivity> Client;
};

std::vector<Tracker> EveryTracker() {
    std::vector<Tracker> all;
    all.push_back({"Jira", std::make_unique<JiraClient>()});
    all.push_back({"Plane", std::make_unique<PlaneClient>()});
    all.push_back({"GitHub", std::make_unique<GitHubClient>("http://bogus.invalid", "ctor-pat")});
    all.push_back({"Linear", std::make_unique<LinearClient>("http://bogus.invalid", "ctor-key")});
    return all;
}

TrackerConfig ConfigFor(const std::string& address, const std::string& tracker) {
    TrackerConfig cfg;
    cfg.TrackerType = tracker;
    cfg.Domain = address;
    cfg.Email = "a@example.com";
    cfg.ApiToken = "token";
    cfg.PlaneUrl = address;
    cfg.PlaneWorkspaceSlug = "ws";
    cfg.PlaneApiKey = "key";
    cfg.GitHubBaseUrl = address;
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = "r";
    cfg.GitHubPat = "pat";
    cfg.LinearBaseUrl = address + "/graphql";
    cfg.LinearApiKey = "key";
    cfg.LinearTeamKey = "ENG";
    return cfg;
}

using Cancelled = std::function<bool()>;
/// Runs one read and returns its error (Ok for a success).
struct Read {
    std::string Name;
    std::function<TrackerError(ITrackerActivity&, const TrackerConfig&, const Cancelled&)> Run;
};

template <typename T> TrackerError ErrorOf(const Result<T, TrackerError>& result) {
    return result.has_value() ? TrackerError::Ok() : result.error();
}

TrackerError ReadActivity(ITrackerActivity& client, const TrackerConfig& cfg, const Cancelled& cancelled) {
    TrackerActivityProgress progress;
    const std::string scope = cfg.TrackerType == "Plane" ? kProject : std::string();
    return ErrorOf(client.FetchUserActivity(cfg, kPerson, "2026-01-01", "2026-01-31", scope, progress, cancelled));
}

std::vector<Read> ReadsOf(const std::string& tracker) {
    std::vector<Read> reads = {{"activity", ReadActivity}};
    if (tracker != "Plane") { // Plane has no groups, and asks nothing
        reads.push_back({"groups", [](ITrackerActivity& client, const TrackerConfig& cfg, const Cancelled& cancelled) {
                             return ErrorOf(client.FetchUserGroupNames(cfg, kPerson, cancelled));
                         }});
        reads.push_back({"members", [](ITrackerActivity& client, const TrackerConfig& cfg, const Cancelled& cancelled) {
                             return ErrorOf(client.FetchGroupMembers(cfg, "Engine (ENG)", cancelled));
                         }});
    }
    return reads;
}

} // namespace

TEST_CASE("Activity lookups: a caller that gave up before the read began is not missed (#3418)") {
    AnyPathServer server;
    for (const Tracker& tracker : EveryTracker()) {
        for (const Read& read : ReadsOf(tracker.Name)) {
            CAPTURE(tracker.Name);
            CAPTURE(read.Name);
            const TrackerError error =
                read.Run(*tracker.Client, ConfigFor(server.Address(), tracker.Name), []() { return true; });
            CHECK(error.Kind == TrackerErrorKind::Cancelled);
            CHECK(server.Requests.load() == 0);
        }
    }
}

TEST_CASE("Activity lookups: a caller that gives up ends the running request (#3418)") {
    // Declared before the server, whose thread uses them until it is joined.
    std::atomic<bool> asked{false};
    std::atomic<unsigned> round{0}; // a new round lets the requests of the earlier ones go
    AnyPathServer server([&]() {
        const unsigned mine = round.load();
        asked.store(true);
        for (int i = 0; i < 400 && round.load() == mine; ++i) { // silent for up to 20 s
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });
    for (const Tracker& tracker : EveryTracker()) {
        for (const Read& read : ReadsOf(tracker.Name)) {
            CAPTURE(tracker.Name);
            CAPTURE(read.Name);
            asked.store(false);
            const auto start = std::chrono::steady_clock::now();
            const TrackerError error = read.Run(*tracker.Client, ConfigFor(server.Address(), tracker.Name),
                                                [&asked]() { return asked.load(); });
            const auto took = std::chrono::steady_clock::now() - start;
            round.fetch_add(1);
            CHECK(error.Kind == TrackerErrorKind::Cancelled);
            CHECK(took < std::chrono::seconds(5));
        }
    }
}

TEST_CASE("Activity lookups: a read that starts does not undo the cancel of the one that runs (#3418)") {
    for (const Tracker& tracker : EveryTracker()) {
        CAPTURE(tracker.Name);
        ITrackerActivity& client = *tracker.Client;
        const TrackerConfig unused = ConfigFor("http://127.0.0.1:1", tracker.Name);
        std::atomic<bool> first{true};
        AnyPathServer server([&client, &unused, &first]() {
            if (first.exchange(false)) {
                client.ClearUserActivity();
                (void)ReadActivity(client, unused, []() { return true; }); // begins, and ends without a request
            }
        });
        const TrackerConfig cfg = ConfigFor(server.Address(), tracker.Name);
        CHECK(ReadActivity(client, cfg, nullptr).Kind == TrackerErrorKind::Cancelled);
        CHECK(server.Requests.load() == 1);
        CHECK(ReadActivity(client, cfg, nullptr).Kind !=
              TrackerErrorKind::Cancelled); // the cancel was for that run only
    }
}
