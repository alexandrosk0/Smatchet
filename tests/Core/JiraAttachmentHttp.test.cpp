// Attachment upload over real cpr HTTP (plan input-ux-w3-attachments-drop-paste, slice S1): the multipart
// helper's failure classification (contract 2: a file that may have reached the tracker is never "not
// applied"), and JiraClient::UploadIssueAttachment / ListIssueAttachments against the in-process httplib
// loopback. The cfg-less paths load ConfigManager::Load() per request, so cases run under TestEnvGuard with
// the loopback config saved (JiraIssueMutationHttp precedent).

#include "JiraCatalogHttpFixture.h"
#include "JiraClient.h"
#include "TestEnvGuard.h"
#include "TrackerHttpUtils.h"

#include <doctest/doctest.h>

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

namespace {

const std::string kUploadPath = "/rest/api/3/issue/SMT-1/attachments";
const std::string kMetaPath = "/rest/api/3/attachment/meta";
const std::string kIssuePath = "/rest/api/3/issue/SMT-1";

void SaveLoopbackJiraConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg = ConfigManager::Load();
    const TrackerConfig loopback = fx.Config();
    cfg.TrackerType = loopback.TrackerType;
    cfg.Domain = loopback.Domain;
    cfg.Email = loopback.Email;
    cfg.ApiToken = loopback.ApiToken;
    ConfigManager::Save(cfg);
}

std::string WriteFile(const smatchet_tests::TestEnvGuard& guard, const std::string& name, const std::string& bytes) {
    const std::string path = guard.DirWithSep() + name;
    ghc::filesystem::ofstream out(ghc::filesystem::u8path(path), std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return path;
}

/// What the loopback saw of the uploaded part.
struct SeenUpload {
    std::mutex Mutex;
    bool HasFile = false;
    std::string FileName;
    std::string Content;
    std::string AtlassianToken;
};

void ScriptUploadEcho(JiraCatalogHttpFixture& fx, const std::shared_ptr<SeenUpload>& seen) {
    fx.ScriptHandler(
        kUploadPath,
        [seen](const httplib::Request& req) {
            std::lock_guard<std::mutex> lock(seen->Mutex);
            seen->HasFile = req.form.has_file("file");
            if (seen->HasFile) {
                const httplib::FormData part = req.form.get_file("file");
                seen->FileName = part.filename;
                seen->Content = part.content;
            }
            seen->AtlassianToken = req.get_header_value("X-Atlassian-Token");
            return nlohmann::json::array({{{"id", "10042"},
                                           {"filename", seen->FileName},
                                           {"size", seen->Content.size()},
                                           {"created", "2026-01-02T03:04:05.000+0000"}}});
        },
        "POST");
}

} // namespace

TEST_CASE("ClassifyMultipartUploadFailure never calls a possibly-sent upload not applied") {
    TrackerMultipartUpload upload;

    SUBCASE("a local read failure is final and nothing was sent") {
        upload.NotSent = true;
        upload.LocalError = "The file could not be read.";
        const TrackerError err = ClassifyMultipartUploadFailure(upload, false, "detail");
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.RequestNotSent);
        CHECK(err.Detail == "The file could not be read.");
    }
    SUBCASE("an over-cap abort may have delivered the body, so it is Transport") {
        upload.OverCap = true;
        upload.Response.status_code = 0;
        const TrackerError err = ClassifyMultipartUploadFailure(upload, false, "detail");
        CHECK(err.Kind == TrackerErrorKind::Transport);
        CHECK_FALSE(err.RequestNotSent);
    }
    SUBCASE("a failure after 100-continue (status 100) is Transport, or Cancelled with no byte sent") {
        upload.Response.status_code = 100;
        upload.Response.error = cpr::Error(CURLE_OPERATION_TIMEDOUT, std::string("timeout"));
        upload.Response.uploaded_bytes = 2 * 1024 * 1024;
        CHECK(ClassifyMultipartUploadFailure(upload, false, "detail").Kind == TrackerErrorKind::Transport);
        CHECK(ClassifyMultipartUploadFailure(upload, true, "detail").Kind == TrackerErrorKind::Transport);
        upload.Response.uploaded_bytes = 0;
        CHECK(ClassifyMultipartUploadFailure(upload, true, "detail").Kind == TrackerErrorKind::Cancelled);
        CHECK(ClassifyMultipartUploadFailure(upload, false, "detail").Kind == TrackerErrorKind::Transport);
    }
    SUBCASE("a connect failure keeps the not-sent classification") {
        upload.Response.status_code = 0;
        upload.Response.error = cpr::Error(CURLE_COULDNT_CONNECT, std::string("refused"));
        const TrackerError err = ClassifyMultipartUploadFailure(upload, false, "detail");
        CHECK(err.Kind == TrackerErrorKind::Transport);
        CHECK(err.RequestNotSent);
    }
    SUBCASE("a timeout with no status and no byte counted may have reached the tracker") {
        upload.Response.status_code = 0;
        upload.Response.error = cpr::Error(CURLE_OPERATION_TIMEDOUT, std::string("timeout"));
        const TrackerError err = ClassifyMultipartUploadFailure(upload, false, "detail");
        CHECK(err.Kind == TrackerErrorKind::Transport);
        CHECK_FALSE(err.RequestNotSent);
    }
    SUBCASE("a cancel before any byte is Cancelled") {
        upload.Response.status_code = 0;
        upload.Response.uploaded_bytes = 0;
        CHECK(ClassifyMultipartUploadFailure(upload, true, "detail").Kind == TrackerErrorKind::Cancelled);
    }
    SUBCASE("a cancel after bytes left is Transport") {
        upload.Response.status_code = 0;
        upload.Response.uploaded_bytes = 4096;
        const TrackerError err = ClassifyMultipartUploadFailure(upload, true, "detail");
        CHECK(err.Kind == TrackerErrorKind::Transport);
        CHECK_FALSE(err.RequestNotSent);
    }
    SUBCASE("an HTTP rejection keeps its status kind") {
        upload.Response.status_code = 413;
        CHECK(ClassifyMultipartUploadFailure(upload, false, "too big").Kind != TrackerErrorKind::Cancelled);
        upload.Response.status_code = 403;
        CHECK(ClassifyMultipartUploadFailure(upload, false, "denied").Kind == TrackerErrorKind::Auth);
    }
}

TEST_CASE("JiraClient::UploadIssueAttachment posts the file under its base name") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackJiraConfig(fx);
    JiraClient client;
    const std::shared_ptr<SeenUpload> seen = std::make_shared<SeenUpload>();
    ScriptUploadEcho(fx, seen);

    SUBCASE("an ASCII path streams from disk") {
        const std::string path = WriteFile(guard, "shot.png", "PNGDATA");
        const auto result = client.UploadIssueAttachment("SMT-1", path);
        REQUIRE(result.has_value());
        CHECK(result.value().Id == "10042");
        CHECK(result.value().FileName == "shot.png");
        CHECK(result.value().SizeBytes == 7);
        std::lock_guard<std::mutex> lock(seen->Mutex);
        CHECK(seen->HasFile);
        CHECK(seen->FileName == "shot.png");
        CHECK(seen->Content == "PNGDATA");
        CHECK(seen->AtlassianToken == "no-check");
    }
    SUBCASE("a zero-byte file with a non-ASCII name uploads") {
        const std::string name = "\xC3\xBC"
                                 "ber.txt"; // "über.txt"
        const std::string path = WriteFile(guard, name, std::string());
        const auto result = client.UploadIssueAttachment("SMT-1", path);
        REQUIRE(result.has_value());
        std::lock_guard<std::mutex> lock(seen->Mutex);
        CHECK(seen->HasFile);
        CHECK(seen->FileName == name);
        CHECK(seen->Content.empty());
    }
    SUBCASE("a non-ASCII file with content uploads byte for byte") {
        const std::string name = "\xC3\xA9t\xC3\xA9.log"; // "été.log"
        const std::string bytes("a\0b\xFF", 4);
        const std::string path = WriteFile(guard, name, bytes);
        const auto result = client.UploadIssueAttachment("SMT-1", path);
        REQUIRE(result.has_value());
        std::lock_guard<std::mutex> lock(seen->Mutex);
        CHECK(seen->Content == bytes);
    }
}

TEST_CASE("JiraClient::UploadIssueAttachment outcomes") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackJiraConfig(fx);
    JiraClient client;
    const std::string path = WriteFile(guard, "notes.txt", "hello");

    SUBCASE("a 2xx with an unreadable body is still a landed upload") {
        fx.ScriptRaw(kUploadPath, 200, "<html>ok</html>", "text/html", "POST");
        const auto result = client.UploadIssueAttachment("SMT-1", path);
        REQUIRE(result.has_value());
        CHECK(result.value().Id.empty());
        CHECK(result.value().FileName == "notes.txt");
        CHECK(result.value().SizeBytes == 5);
    }
    SUBCASE("a cancel set before the upload sends nothing") {
        fx.ScriptJson(kUploadPath, nlohmann::json::array(), "POST");
        const std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(true);
        client.SetMutationCancelToken(cancel);
        const auto result = client.UploadIssueAttachment("SMT-1", path);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().Kind == TrackerErrorKind::Cancelled);
        CHECK(fx.RequestCount(kUploadPath) == 0);
    }
    SUBCASE("attachments turned off on the site refuse the upload before it is sent") {
        fx.ScriptJson(kMetaPath, nlohmann::json{{"enabled", false}, {"uploadLimit", 0}});
        const auto result = client.UploadIssueAttachment("SMT-1", path);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(fx.RequestCount(kUploadPath) == 0);
    }
    SUBCASE("the site upload limit caps the file size") {
        fx.ScriptJson(kMetaPath, nlohmann::json{{"enabled", true}, {"uploadLimit", 3}});
        const auto result = client.UploadIssueAttachment("SMT-1", path);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(fx.RequestCount(kUploadPath) == 0);
    }
    SUBCASE("a transient meta failure is asked again on the next upload") {
        fx.ScriptStatus(kMetaPath, 503);
        fx.ScriptJson(kUploadPath, nlohmann::json::array(), "POST");
        CHECK(client.UploadIssueAttachment("SMT-1", path).has_value());
        const int afterFirst = fx.RequestCount(kMetaPath);
        CHECK(afterFirst >= 1);
        CHECK(client.UploadIssueAttachment("SMT-1", path).has_value());
        CHECK(fx.RequestCount(kMetaPath) > afterFirst);
    }
    SUBCASE("a missing file is refused locally") {
        const auto result = client.UploadIssueAttachment("SMT-1", guard.DirWithSep() + "gone.txt");
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().Kind == TrackerErrorKind::InvalidRequest);
    }
}

TEST_CASE("JiraClient::ListIssueAttachments reads the issue's attachment field") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackJiraConfig(fx);
    JiraClient client;

    fx.ScriptJson(kIssuePath, nlohmann::json::parse(R"({"key":"SMT-1","fields":{"attachment":[
        {"id":"1","filename":"../evil.png","size":10,"created":"2026-01-01T00:00:00.000Z"}]}})"));
    const auto result = client.ListIssueAttachments("SMT-1");
    REQUIRE(result.has_value());
    REQUIRE(result.value().size() == 1);
    CHECK(result.value()[0].Id == "1");
    CHECK(result.value()[0].FileName.find('/') == std::string::npos);
    CHECK(result.value()[0].SizeBytes == 10);
}
