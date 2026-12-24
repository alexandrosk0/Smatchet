// TrackerDownloadLogged across redirects, over real cpr GETs against in-process loopback servers. The request
// carries the tracker credentials, so what matters is which server receives them. Needs cpr + httplib + the core
// archive, hence this rig.

#include <doctest/doctest.h>

#include "Tracker/TrackerHttpUtils.h"
#include "UrlAuthorityPure.h"

#include <httplib.h>

#include <atomic>
#include <chrono>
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
                cookie_ = req.get_header_value("Cookie");
            }
            hits_.fetch_add(1);
            res.set_content("bytes", "image/png");
        });
        server_.Get("/go", [this](const httplib::Request&, httplib::Response& res) {
            res.status = 302;
            res.set_header("Location", Location);
            res.set_header("Set-Cookie", "session=1; Path=/");
            res.set_content("moved", "text/plain");
        });
        server_.Get("/login", [](const httplib::Request&, httplib::Response& res) {
            res.status = 302;
            res.set_header("Set-Cookie", "session=1; Path=/");
            res.set_header("Location", "/members");
        });
        server_.Get("/members", [](const httplib::Request& req, httplib::Response& res) {
            res.status = req.get_header_value("Cookie") == "session=1" ? 200 : 403;
        });
        server_.Get("/slow", [](const httplib::Request&, httplib::Response& res) {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            res.status = 302;
            res.set_header("Location", "/slow");
        });
        server_.Get("/a b.png", [](const httplib::Request&, httplib::Response& res) { res.status = 200; });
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

    std::string Cookie() {
        std::lock_guard<std::mutex> lock(mutex_);
        return cookie_;
    }

    std::string Location; // set before the request

  private:
    httplib::Server server_;
    std::thread thread_;
    int port_ = 0;
    std::atomic<int> hits_{0};
    std::mutex mutex_;
    std::string authorization_;
    std::string cookie_;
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

TEST_CASE("a download redirected to another port of the same host arrives without the credentials" *
          doctest::test_suite("[high-risk]")) {
    FileServer site;
    FileServer other;
    site.Location = other.Url("/file");
    const TrackerDownloadResult r = Download(site.Url("/go"));
    CHECK(r.Http.IsOk());
    CHECK(r.Body == "bytes");
    CHECK(r.Http.Response.url.str() == other.Url("/file"));
    REQUIRE(other.Hits() == 1);
    CHECK(other.Authorization().empty());
    CHECK(other.Cookie().empty()); // cookies ignore the port, so curl alone would send it

    // Once dropped they stay dropped, also when the other server sends the request back.
    other.Location = site.Url("/file");
    site.Location = other.Url("/go");
    CHECK(Download(site.Url("/go")).Http.IsOk());
    REQUIRE(site.Hits() == 1);
    CHECK(site.Authorization().empty());
}

TEST_CASE("a download stops at a redirect it may not follow and at a redirect loop") {
    FileServer site;
    for (const std::string& location : {std::string("file:///etc/hostname"), std::string("ftp://127.0.0.1/file"),
                                        std::string("http://user:pw@127.0.0.1/file"), std::string("/go")}) {
        CAPTURE(location);
        site.Location = location;
        const TrackerDownloadResult r = Download(site.Url("/go"));
        CHECK_FALSE(r.Http.IsOk());
        CHECK(r.Http.Status() == 302);
        CHECK(r.Http.Response.url.str() == site.Url("/go"));
    }
    CHECK(site.Hits() == 0);
}

TEST_CASE("a redirected download keeps its cookies and may name a file with a space") {
    FileServer site;
    CHECK(Download(site.Url("/login")).Http.Status() == 200);
    for (const std::string& location : {std::string("/a b.png"), site.Url("/a b.png")}) {
        CAPTURE(location);
        site.Location = location;
        CHECK(Download(site.Url("/go")).Http.Status() == 200);
    }
}

TEST_CASE("a download whose server or redirect target is unreachable or too slow reads as offline") {
    CHECK(Download("http://127.0.0.1:1/file").Http.Error.Kind == TrackerErrorKind::Transport);
    FileServer site;
    site.Location = "http://127.0.0.1:1/file";
    CHECK(Download(site.Url("/go")).Http.Error.Kind == TrackerErrorKind::Transport);
    // The time limit covers the whole chain: with 700 ms per step this would end at the redirect cap with a 302.
    const TrackerDownloadResult slow = TrackerDownloadLogged("Test", site.Url("/slow"), cpr::Header{}, 1024, 700);
    CHECK(slow.Http.Error.Kind == TrackerErrorKind::Transport);
}

TEST_CASE("DecideRedirect keeps the credentials on one origin and refuses a step to plain http" *
          doctest::test_suite("[high-risk]")) {
    using smatchet::url_authority::DecideRedirect;
    using smatchet::url_authority::RedirectStep;
    const std::string from = "https://jira.example/a";
    CHECK(DecideRedirect(from, "https://jira.example/b?x=http://y") == RedirectStep::KeepCredentials);
    CHECK(DecideRedirect(from, "HTTPS://Jira.Example:443/b") == RedirectStep::KeepCredentials);
    CHECK(DecideRedirect("https://jira.example:8443/a", "https://jira.example:8443") == RedirectStep::KeepCredentials);
    CHECK(DecideRedirect(from, "https://jira.example:8443/b") == RedirectStep::DropCredentials);
    CHECK(DecideRedirect(from, "https://jira.example:80/b") == RedirectStep::DropCredentials);
    CHECK(DecideRedirect(from, "https://media.example/b") == RedirectStep::DropCredentials);
    CHECK(DecideRedirect(from, "https://jira.example.evil.example/b") == RedirectStep::DropCredentials);
    CHECK(DecideRedirect("http://jira.example/a", "https://jira.example/a") == RedirectStep::DropCredentials);
    CHECK(DecideRedirect(from, "http://jira.example/b") == RedirectStep::Refuse);
    CHECK(DecideRedirect(from, "http://jira.example:443/b") == RedirectStep::Refuse);
    CHECK(DecideRedirect(from, "https://jira.example@evil.example/b") == RedirectStep::Refuse);
    CHECK(DecideRedirect(from, "https:///b") == RedirectStep::Refuse);
    CHECK(DecideRedirect(from, "/b") == RedirectStep::Refuse);
    CHECK(DecideRedirect(from, "") == RedirectStep::Refuse);
}

TEST_CASE("a Location header is judged as the server sent it, before any library tidies it" *
          doctest::test_suite("[high-risk]")) {
    using smatchet::url_authority::AnyLocationHeaderIsAmbiguous;
    using smatchet::url_authority::IsAmbiguousLocation;

    // libcurl 8 resolves "https://site@other/" to "https://other/": the resolved target alone hides the user name.
    CHECK(IsAmbiguousLocation("https://jira.example@evil.example/b"));
    CHECK(IsAmbiguousLocation("  http://user:pw@127.0.0.1/file"));
    CHECK(IsAmbiguousLocation("//user@evil.example/b"));
    CHECK(IsAmbiguousLocation("https://jira.example\\@evil.example/"));
    CHECK(IsAmbiguousLocation("https://jira.example%2f.evil.example/"));
    CHECK(IsAmbiguousLocation("custom+scheme://a@b/"));
    // libcurl reads one to three slashes or backslashes after the scheme as the start of the host.
    CHECK(IsAmbiguousLocation("https:/a@b/"));
    CHECK(IsAmbiguousLocation("https:///a@b/"));
    CHECK(IsAmbiguousLocation("https:\\\\a@b/"));
    CHECK(IsAmbiguousLocation("\\\\a@b/"));

    CHECK_FALSE(IsAmbiguousLocation("https://jira.example/b"));
    CHECK_FALSE(IsAmbiguousLocation("https://jira.example:8443 "));
    CHECK_FALSE(IsAmbiguousLocation("https://[::1]:8080/b"));
    CHECK_FALSE(IsAmbiguousLocation("//media.example/b"));
    // A relative reference has no authority: an '@' or a URL in its path or query is only data.
    CHECK_FALSE(IsAmbiguousLocation("/b?next=https://a@b/"));
    CHECK_FALSE(IsAmbiguousLocation("user@example/b"));
    CHECK_FALSE(IsAmbiguousLocation("/a@b"));
    CHECK_FALSE(IsAmbiguousLocation("https:"));
    CHECK_FALSE(IsAmbiguousLocation("https:a@b")); // no slash: libcurl refuses it, and it names no host
    CHECK_FALSE(IsAmbiguousLocation("https:/jira.example/b"));
    CHECK_FALSE(IsAmbiguousLocation("a b.png"));
    CHECK_FALSE(IsAmbiguousLocation(""));
    CHECK_FALSE(IsAmbiguousLocation("   "));

    CHECK(AnyLocationHeaderIsAmbiguous("HTTP/1.1 302 Found\r\nLocation: https://a@b/\r\n\r\n"));
    CHECK(AnyLocationHeaderIsAmbiguous("HTTP/1.1 302 Found\nlocation:https://a@b/\n"));
    CHECK(AnyLocationHeaderIsAmbiguous("LOCATION: https://a@b/")); // no line end at all
    // Whichever of two the library acts on, one ambiguous header refuses the redirect.
    CHECK(AnyLocationHeaderIsAmbiguous("Location: https://b/\r\nLocation: https://a@b/\r\n"));
    CHECK(AnyLocationHeaderIsAmbiguous("Location: https://a@b/\r\nLocation: https://b/\r\n"));

    CHECK_FALSE(AnyLocationHeaderIsAmbiguous("HTTP/1.1 302 Found\r\nLocation: https://b/c\r\n\r\n"));
    CHECK_FALSE(AnyLocationHeaderIsAmbiguous("Content-Location: https://a@b/\r\nLocation: /c\r\n"));
    CHECK_FALSE(AnyLocationHeaderIsAmbiguous("X-Note: Location: https://a@b/\r\n"));
    CHECK_FALSE(AnyLocationHeaderIsAmbiguous(""));
}
