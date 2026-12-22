// TrackerDownloadLogged across redirects, over real cpr GETs against in-process loopback servers. The request
// carries the tracker credentials, so what matters is which server receives them. Needs cpr + httplib + the core
// archive, hence this rig.

#include <doctest/doctest.h>

#include "Tracker/TrackerHttpUtils.h"

#include <httplib.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

namespace {

// Serves /file, and redirects /go to whatever `Location` says. Remembers what reached /file.
class FileServer {
  public:
    FileServer() {
        server_.Get("/file", [this](const httplib::Request& req, httplib::Response& res) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                authorization_ = req.get_header_value("Authorization");
            }
            hits_.fetch_add(1);
            res.set_content("bytes", "image/png");
        });
        server_.Get("/go", [this](const httplib::Request&, httplib::Response& res) {
            res.status = 302;
            res.set_header("Location", Location);
            res.set_content("moved", "text/plain");
        });
        port_ = server_.bind_to_any_port("127.0.0.1");
        thread_ = std::thread([this]() { server_.listen_after_bind(); });
        server_.wait_until_ready();
    }
    ~FileServer() {
        server_.stop();
        if (thread_.joinable()) {
            thread_.join();
        }
    }
    FileServer(const FileServer&) = delete;
    FileServer& operator=(const FileServer&) = delete;

    std::string Url(const std::string& path) const { return "http://127.0.0.1:" + std::to_string(port_) + path; }
    int Hits() const { return hits_.load(); }
    std::string Authorization() {
        std::lock_guard<std::mutex> lock(mutex_);
        return authorization_;
    }

    std::string Location; // set before the request

  private:
    httplib::Server server_;
    std::thread thread_;
    int port_ = 0;
    std::atomic<int> hits_{0};
    std::mutex mutex_;
    std::string authorization_;
};

TrackerDownloadResult Download(const std::string& url) {
    return TrackerDownloadLogged("Test", url, cpr::Header{{"Authorization", "Basic secret"}}, 1024, 10000);
}

} // namespace

TEST_CASE("a download follows a redirect on the same server and keeps its credentials") {
    FileServer site;
    for (const std::string& location : {std::string("/file"), site.Url("/file")}) {
        CAPTURE(location);
        site.Location = location;
        const TrackerDownloadResult r = Download(site.Url("/go"));
        CHECK(r.Http.IsOk());
        CHECK(r.Body == "bytes"); // not the redirect's own body in front of it
        CHECK(r.Http.Response.url.str() == site.Url("/file"));
        CHECK(site.Authorization() == "Basic secret");
    }
    CHECK(site.Hits() == 2);
}

TEST_CASE("a download without a redirect returns the body, the status and the cap") {
    FileServer site;
    const TrackerDownloadResult ok = Download(site.Url("/file"));
    CHECK(ok.Http.IsOk());
    CHECK(ok.Body == "bytes");
    CHECK_FALSE(ok.SizeExceeded);
    CHECK(Download(site.Url("/missing")).Http.Status() == 404);
    const TrackerDownloadResult capped = TrackerDownloadLogged("Test", site.Url("/file"), cpr::Header{}, 4, 10000);
    CHECK(capped.SizeExceeded);
    CHECK(capped.Body.empty());
}
