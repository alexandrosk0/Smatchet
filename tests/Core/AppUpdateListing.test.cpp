// The in-app updater, step by step (release gate R8, audit finding 6): which release a listing leads
// to, what a broken or hostile listing does, and what the download and the launch refuse.
//
// Nothing here reaches GitHub. The listing is either a string handed to the judging step, or served
// by a stand-in on the loopback interface. The steps are the ones AttachmentAppUpdateService runs,
// reached through the private header beside its source file; the service itself only adds GitHub's
// address, the size limit and the launch through the shell.

#include "../../Source/Core/src/AppUpdateInternal.h"
#include "../support/JiraCatalogHttpFixture.h"
#include "../support/ScopedEnvVar.h"

#include <doctest/doctest.h>
#if defined(_WIN32)
#include <windows.h>
#endif

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>

using smatchet::app_update::internal::CheckForAppUpdateAt;
using smatchet::app_update::internal::SelectUpdateFromReleaseListing;

namespace {

const char* const kRepo = "owner/app";
const char* const kCurrent = "1.2.3";

std::string InstallerUrl(const std::string& tag) {
    return std::string("https://github.com/") + kRepo + "/releases/download/" + tag + "/App-" + tag +
           "-windows-setup.exe";
}

// One entry of the listing, shaped like GitHub's, with the installer every release carries.
nlohmann::json Release(const std::string& tag, bool draft, bool prerelease) {
    nlohmann::json asset;
    asset["name"] = "App-" + tag + "-windows-setup.exe";
    asset["browser_download_url"] = InstallerUrl(tag);
    nlohmann::json release;
    release["tag_name"] = tag;
    release["draft"] = draft;
    release["prerelease"] = prerelease;
    release["html_url"] = std::string("https://github.com/") + kRepo + "/releases/tag/" + tag;
    release["body"] = "  Notes for " + tag + "\n";
    release["assets"] = nlohmann::json::array();
    release["assets"].push_back(asset);
    return release;
}

nlohmann::json Full(const std::string& tag) { return Release(tag, false, false); }
nlohmann::json Prerelease(const std::string& tag) { return Release(tag, false, true); }
nlohmann::json Draft(const std::string& tag) { return Release(tag, true, false); }

std::string Listing(std::initializer_list<nlohmann::json> releases) {
    nlohmann::json listing = nlohmann::json::array();
    for (const nlohmann::json& release : releases) {
        listing.push_back(release);
    }
    return listing.dump();
}

AppUpdateInfo Judge(const std::string& listing, bool includePrerelease, const std::string& current = kCurrent) {
    return SelectUpdateFromReleaseListing(listing, current, kRepo, includePrerelease);
}

bool Offers(const AppUpdateInfo& info, const std::string& tag) {
    return info.Ok && info.UpdateAvailable && info.ReleaseTag == tag &&
           info.InstallerAsset.DownloadUrl == InstallerUrl(tag);
}

bool UpToDate(const AppUpdateInfo& info) { return info.Ok && !info.UpdateAvailable && info.Error.empty(); }

} // namespace

// ---- Channels: who is offered what ----

TEST_CASE("update listing: a prerelease is offered only to users who asked for prereleases") {
    const std::string listing = Listing({Prerelease("v1.3.0"), Full("v1.2.3")});

    const AppUpdateInfo stable = Judge(listing, false);
    CHECK(UpToDate(stable));
    CHECK(stable.LatestVersion == "1.2.3");
    CHECK(stable.InstallerAsset.DownloadUrl == InstallerUrl("v1.2.3")); // named, but not an update

    const AppUpdateInfo early = Judge(listing, true);
    CHECK(Offers(early, "v1.3.0"));
    CHECK(early.LatestVersion == "1.3.0");
    CHECK(early.ReleaseNotes == "Notes for v1.3.0");
    CHECK(early.InstallerAsset.Name == "App-v1.3.0-windows-setup.exe");
}

TEST_CASE("update listing: a promoted release is offered to everyone") {
    // Promotion changes the prerelease flag of the same release and nothing else.
    const std::string listing = Listing({Full("v1.3.0"), Full("v1.2.3")});
    CHECK(Offers(Judge(listing, false), "v1.3.0"));
    CHECK(Offers(Judge(listing, true), "v1.3.0"));
}

TEST_CASE("update listing: a draft is never offered, whatever its flags") {
    nlohmann::json draftPrerelease = Release("v1.4.0", true, true);
    const std::string listing = Listing({Draft("v1.5.0"), draftPrerelease, Full("v1.2.3")});
    CHECK(UpToDate(Judge(listing, false)));
    CHECK(UpToDate(Judge(listing, true)));
}

TEST_CASE("update listing: a withdrawn prerelease is no longer offered, and nothing lower is offered in its place") {
    // The prerelease v1.3.0 was made a draft again (or deleted): its users stay on 1.3.0.
    const std::string withdrawn = Listing({Draft("v1.3.0"), Full("v1.2.3")});
    CHECK(UpToDate(Judge(withdrawn, true, "1.3.0")));
    CHECK(UpToDate(Judge(Listing({Full("v1.2.3")}), true, "1.3.0")));
    // The fix goes out as a higher version, which they are offered.
    CHECK(Offers(Judge(Listing({Prerelease("v1.3.1"), Draft("v1.3.0"), Full("v1.2.3")}), true, "1.3.0"), "v1.3.1"));
}

TEST_CASE("update listing: older, equal and newer versions") {
    CHECK(UpToDate(Judge(Listing({Full("v1.2.2")}), false)));
    CHECK(UpToDate(Judge(Listing({Full("v1.2.3")}), false)));
    CHECK(Offers(Judge(Listing({Full("v1.2.4")}), false), "v1.2.4"));
    CHECK(Offers(Judge(Listing({Full("v1.10.0")}), false), "v1.10.0")); // numbers, not text: 10 > 2
    CHECK(Offers(Judge(Listing({Full("v2.0.0")}), false), "v2.0.0"));
    CHECK(Offers(Judge(Listing({Full("1.2.4")}), false), "1.2.4")); // a tag without the leading v
}

TEST_CASE("update listing: a suffix after the version is not part of the comparison") {
    // "1.3.0-rc1" and "1.3.0" are the same version to the updater. A release is therefore promoted
    // under its own tag: a build tagged with a suffix would never be offered the final one.
    CHECK(UpToDate(Judge(Listing({Prerelease("v1.2.3-prerelease")}), true)));
    CHECK(UpToDate(Judge(Listing({Full("v1.2.3")}), false, "1.2.3-prerelease")));
    CHECK(Offers(Judge(Listing({Prerelease("v1.2.4-rc1")}), true), "v1.2.4-rc1"));
}

TEST_CASE("update listing: only the first usable entry is judged") {
    // The listing arrives newest first. An entry that is older than this build ends the search, so a
    // newer one further down is not offered; and a release beyond the listing is never seen at all.
    CHECK(UpToDate(Judge(Listing({Full("v1.2.0"), Full("v1.9.0")}), false)));

    nlohmann::json tenPrereleases = nlohmann::json::array();
    for (int patch = 0; patch < 10; ++patch) {
        tenPrereleases.push_back(Prerelease("v1.3." + std::to_string(patch)));
    }
    // Ten prereleases fill the listing: a stable user is told nothing newer exists, although the
    // full release v1.2.4 would be the eleventh entry. One prerelease at a time keeps this away.
    const AppUpdateInfo stable = Judge(tenPrereleases.dump(), false);
    CHECK(UpToDate(stable));
    CHECK(stable.LatestVersion.empty());
}

TEST_CASE("update listing: entries that are not releases with a version are passed over") {
    nlohmann::json noTag = Full("v9.9.9");
    noTag.erase("tag_name");
    const std::string listing =
        Listing({nlohmann::json("text"), nlohmann::json(7), nlohmann::json(nullptr), nlohmann::json::array(),
                 Full("nightly"), Full("v1.x.0"), Full("v99999999999999999999.0.0"), noTag, Full("v1.2.4")});
    CHECK(Offers(Judge(listing, false), "v1.2.4"));
    CHECK(UpToDate(Judge("[]", false)));
    // A tag that is text but no version (a nightly build's) is a release this check does not offer,
    // not a listing it cannot read.
    CHECK(UpToDate(Judge(Listing({Full("nightly"), Full("v1.x.0")}), false)));
}

TEST_CASE("update listing: a listing with no entry that can be read is a failed check, never up to date") {
    nlohmann::json noTag = Full("v9.9.9");
    noTag.erase("tag_name");
    nlohmann::json numberTag = Full("v9.9.9");
    numberTag["tag_name"] = 999;
    nlohmann::json nullTag = Full("v9.9.9");
    nullTag["tag_name"] = nullptr;
    nlohmann::json listTag = Full("v9.9.9");
    listTag["tag_name"] = nlohmann::json::array();
    const std::string listings[] = {
        Listing({numberTag}),
        Listing({nullTag}),
        Listing({listTag}),
        Listing({noTag}),
        Listing({nlohmann::json("text")}),
        Listing({nlohmann::json(7), nlohmann::json(nullptr), nlohmann::json::array()}),
        Listing({nlohmann::json(7), numberTag, Full("nightly")}),
    };
    for (const std::string& listing : listings) {
        CAPTURE(listing);
        for (const bool includePrerelease : {false, true}) {
            AppUpdateInfo info;
            REQUIRE_NOTHROW(info = Judge(listing, includePrerelease));
            CHECK_FALSE(info.Ok);
            CHECK_FALSE(info.UpdateAvailable);
            CHECK(info.Error == "Update check failed: unexpected GitHub response shape.");
            CHECK(info.ReleaseTag.empty());
            CHECK(info.InstallerAsset.DownloadUrl.empty());
        }
    }
    // An unreadable entry the user's channel would not have been offered anyway is no failure:
    // a draft is passed over before its tag is read.
    nlohmann::json draftWithoutTag = Draft("v9.9.9");
    draftWithoutTag.erase("tag_name");
    CHECK(UpToDate(Judge(Listing({draftWithoutTag}), false)));
    CHECK(UpToDate(Judge(Listing({draftWithoutTag}), true)));
    // So is a prerelease for a user of the stable channel; a user who asked for prereleases would
    // have been offered it, and for them the listing cannot be read.
    nlohmann::json prereleaseWithoutTag = Prerelease("v9.9.9");
    prereleaseWithoutTag.erase("tag_name");
    CHECK(UpToDate(Judge(Listing({prereleaseWithoutTag}), false)));
    const AppUpdateInfo asked = Judge(Listing({prereleaseWithoutTag}), true);
    CHECK_FALSE(asked.Ok);
    CHECK(asked.Error == "Update check failed: unexpected GitHub response shape.");
}

// ---- The installer named by the listing ----

TEST_CASE("update listing: a newer release without a usable installer is reported, not offered") {
    const char* const kNoInstaller = "A newer release exists, but no Windows installer asset was found.";

    SUBCASE("no assets at all") {
        nlohmann::json release = Full("v1.3.0");
        release["assets"] = nlohmann::json::array();
        const AppUpdateInfo info = Judge(Listing({release}), false);
        CHECK(info.Ok);
        CHECK_FALSE(info.UpdateAvailable);
        CHECK(info.Error == kNoInstaller);
    }
    SUBCASE("assets is not a list, or holds things that are not assets") {
        nlohmann::json release = Full("v1.3.0");
        release["assets"] = "none";
        CHECK(Judge(Listing({release}), false).Error == kNoInstaller);
        release["assets"] = nlohmann::json::array({1, "x", nullptr});
        CHECK(Judge(Listing({release}), false).Error == kNoInstaller);
        release.erase("assets");
        CHECK(Judge(Listing({release}), false).Error == kNoInstaller);
    }
    SUBCASE("the files have other names") {
        nlohmann::json release = Full("v1.3.0");
        release["assets"][0]["name"] = "App-v1.3.0-macos.dmg";
        nlohmann::json sums;
        sums["name"] = "SHA256SUMS.txt";
        sums["browser_download_url"] =
            std::string("https://github.com/") + kRepo + "/releases/download/v1.3.0/SHA256SUMS.txt";
        release["assets"].push_back(sums);
        const AppUpdateInfo info = Judge(Listing({release}), false);
        CHECK_FALSE(info.UpdateAvailable);
        CHECK(info.Error == kNoInstaller);
        CHECK(info.InstallerAsset.DownloadUrl.empty());
    }
    SUBCASE("the installer's address is not a release file of the repository") {
        const std::string elsewhere[] = {
            "https://example.com/owner/app/releases/download/v1.3.0/App-v1.3.0-windows-setup.exe",
            "https://github.com/other/app/releases/download/v1.3.0/App-v1.3.0-windows-setup.exe",
            "http://github.com/owner/app/releases/download/v1.3.0/App-v1.3.0-windows-setup.exe",
            "",
        };
        for (const std::string& address : elsewhere) {
            CAPTURE(address);
            nlohmann::json release = Full("v1.3.0");
            release["assets"][0]["browser_download_url"] = address;
            const AppUpdateInfo info = Judge(Listing({release}), false);
            CHECK_FALSE(info.UpdateAvailable);
            CHECK(info.InstallerAsset.DownloadUrl.empty());
            CHECK(info.Error == kNoInstaller);
        }
    }
}

TEST_CASE("update listing: an installer elsewhere is passed over for the one in the repository") {
    nlohmann::json release = Full("v1.3.0");
    nlohmann::json planted;
    planted["name"] = "Evil-windows-setup.exe";
    planted["browser_download_url"] = "https://example.com/Evil-windows-setup.exe";
    nlohmann::json assets = nlohmann::json::array();
    assets.push_back(planted);
    assets.push_back(release["assets"][0]);
    release["assets"] = assets;
    CHECK(Offers(Judge(Listing({release}), false), "v1.3.0"));
}

// ---- Broken and hostile answers ----

TEST_CASE("update listing: an answer that is not a listing is a failed check, and nothing is thrown") {
    const std::string full = Listing({Full("v1.3.0")});
    const std::string notListings[] = {
        "",
        " ",
        "{",
        "[",
        "[{\"tag_name\": \"v1.3.0\"",
        full.substr(0, full.size() / 2), // cut off half-way
        full + "trailing",
        "<html><body>Service unavailable</body></html>",
        std::string("[\0]", 3),
        "\xff\xfe\xfd",
    };
    for (const std::string& text : notListings) {
        CAPTURE(text);
        AppUpdateInfo info;
        REQUIRE_NOTHROW(info = Judge(text, true));
        CHECK_FALSE(info.Ok);
        CHECK_FALSE(info.UpdateAvailable);
        CHECK(info.Error.rfind("Update check failed to parse GitHub response: ", 0) == 0);
        CHECK(info.InstallerAsset.DownloadUrl.empty());
    }
    // Valid JSON of another shape: GitHub's own error object, a number, a string.
    const std::string otherShapes[] = {"{\"message\": \"API rate limit exceeded\"}", "7", "\"text\"", "null", "true"};
    for (const std::string& text : otherShapes) {
        CAPTURE(text);
        AppUpdateInfo info;
        REQUIRE_NOTHROW(info = Judge(text, true));
        CHECK_FALSE(info.Ok);
        CHECK(info.Error == "Update check failed: unexpected GitHub response shape.");
    }
}

TEST_CASE("update listing: a deeply nested answer is refused by the bounded parser, not walked") {
    // 100 000 levels: a recursive parser, or the recursive teardown of what it built, would run out
    // of stack. The bounded parser stops at its depth limit and nothing is built.
    const std::size_t depth = 100000;
    std::string nested(depth, '[');
    nested.append(depth, ']');
    AppUpdateInfo info;
    REQUIRE_NOTHROW(info = Judge(nested, true));
    CHECK_FALSE(info.Ok);
    CHECK(info.Error.rfind("Update check failed to parse GitHub response: ", 0) == 0);

    // The same inside an otherwise good release.
    std::string inside = "[{\"tag_name\":\"v1.3.0\",\"draft\":false,\"prerelease\":false,\"assets\":";
    inside.append(depth, '[');
    inside.append(depth, ']');
    inside += "}]";
    REQUIRE_NOTHROW(info = Judge(inside, true));
    CHECK_FALSE(info.Ok);
    CHECK_FALSE(info.UpdateAvailable);
}

TEST_CASE("update listing: a release without notes is judged like any other") {
    // GitHub answers `"body": null` for a release published without notes.
    nlohmann::json nullNotes = Full("v1.3.0");
    nullNotes["body"] = nullptr;
    AppUpdateInfo info;
    REQUIRE_NOTHROW(info = Judge(Listing({nullNotes}), false));
    CHECK(Offers(info, "v1.3.0"));
    CHECK(info.ReleaseNotes.empty());

    nlohmann::json noNotes = Full("v1.3.0");
    noNotes.erase("body");
    noNotes["html_url"] = 7;
    REQUIRE_NOTHROW(info = Judge(Listing({noNotes}), false));
    CHECK(Offers(info, "v1.3.0"));
    CHECK(info.ReleaseUrl.empty());
}

TEST_CASE("update listing: an entry whose flags are not booleans is not offered, and nothing is thrown") {
    // Fail closed: "is this a draft, is this a prerelease" must be answered, as a boolean, with no.
    const nlohmann::json notBooleans[] = {nlohmann::json("false"), nlohmann::json(0), nlohmann::json(nullptr),
                                          nlohmann::json::array(), nlohmann::json::object()};
    for (const char* const flag : {"draft", "prerelease"}) {
        for (const nlohmann::json& value : notBooleans) {
            CAPTURE(flag);
            CAPTURE(value.dump());
            nlohmann::json release = Full("v1.3.0");
            release[flag] = value;
            AppUpdateInfo info;
            REQUIRE_NOTHROW(info = Judge(Listing({release, Full("v1.2.3")}), true));
            CHECK(UpToDate(info)); // passed over; the entry after it is the one judged
            CHECK(info.LatestVersion == "1.2.3");
        }
        // Nothing else to judge: the check says it could not read the listing, not "up to date".
        nlohmann::json missing = Full("v1.3.0");
        missing.erase(flag);
        AppUpdateInfo info;
        REQUIRE_NOTHROW(info = Judge(Listing({missing}), true));
        CHECK_FALSE(info.Ok);
        CHECK_FALSE(info.UpdateAvailable);
        CHECK(info.Error == "Update check failed: unexpected GitHub response shape.");
        CHECK(info.InstallerAsset.DownloadUrl.empty());
    }
}

TEST_CASE("update listing: a tag or a file name of the wrong type is passed over, and nothing is thrown") {
    nlohmann::json numberTag = Full("v1.3.0");
    numberTag["tag_name"] = 130;
    AppUpdateInfo info;
    REQUIRE_NOTHROW(info = Judge(Listing({numberTag, Full("v1.2.4")}), false));
    CHECK(Offers(info, "v1.2.4"));

    nlohmann::json nullAssetName = Full("v1.3.0");
    nlohmann::json good = nullAssetName["assets"][0];
    nullAssetName["assets"][0]["name"] = nullptr;
    nullAssetName["assets"].push_back(good);
    REQUIRE_NOTHROW(info = Judge(Listing({nullAssetName}), false));
    CHECK(Offers(info, "v1.3.0")); // the first file is passed over, the second is the installer

    nlohmann::json numberAddress = Full("v1.3.0");
    numberAddress["assets"][0]["browser_download_url"] = 443;
    REQUIRE_NOTHROW(info = Judge(Listing({numberAddress}), false));
    CHECK_FALSE(info.UpdateAvailable);
    CHECK(info.Error == "A newer release exists, but no Windows installer asset was found.");
}

// ---- The request, against a stand-in on the loopback interface ----

namespace {

// A stand-in for api.github.com: plain HTTP on 127.0.0.1, reached without any proxy.
struct ListingServer {
    ListingServer() { smatchet_tests::ClearProxyEnvironment(env); }
    std::string Url(const std::string& path = "/releases") const {
        return "http://127.0.0.1:" + std::to_string(http.Port()) + path;
    }
    AppUpdateInfo Check(bool includePrerelease = false, const std::string& path = "/releases") const {
        return CheckForAppUpdateAt(Url(path), kRepo, kCurrent, includePrerelease);
    }
    smatchet_tests::ScopedEnvVars env;
    JiraCatalogHttpFixture http;
};

} // namespace

TEST_CASE("update request: a listing served over HTTP is judged like any other") {
    ListingServer server;
    server.http.ScriptRaw("/releases", 200, Listing({Prerelease("v1.4.0"), Full("v1.3.0"), Full("v1.2.3")}),
                          "application/json");
    CHECK(Offers(server.Check(false), "v1.3.0"));
    CHECK(Offers(server.Check(true), "v1.4.0"));
    CHECK(server.http.RequestCount("/releases") == 2); // each check asks again
}

TEST_CASE("update request: an error answer is a failed check that names the status") {
    ListingServer server;
    const int statuses[] = {301, 403, 404, 429, 500, 503};
    for (const int status : statuses) {
        CAPTURE(status);
        // 301 without a Location is not followed and is not a listing.
        server.http.ScriptRaw("/releases", status, "{\"message\": \"no\"}", "application/json");
        AppUpdateInfo info;
        REQUIRE_NOTHROW(info = server.Check());
        CHECK_FALSE(info.Ok);
        CHECK_FALSE(info.UpdateAvailable);
        CHECK(info.Error == "Update check failed: GitHub returned HTTP " + std::to_string(status));
    }
}

TEST_CASE("update request: a failed check is not kept, and the next one asks again") {
    ListingServer server;
    server.http.ScriptRaw("/releases", 503, "", "text/plain");
    CHECK_FALSE(server.Check().Ok);
    CHECK_FALSE(server.Check().Ok);
    server.http.ScriptRaw("/releases", 200, Listing({Full("v1.3.0")}), "application/json");
    CHECK(Offers(server.Check(), "v1.3.0"));
    CHECK(server.http.RequestCount("/releases") == 3);
    // And a good answer is not kept either: the service going away is seen at once.
    server.http.ScriptRaw("/releases", 500, "", "text/plain");
    CHECK_FALSE(server.Check().Ok);
    // A listing that cannot be read is a failed check like any other, and is not kept.
    server.http.ScriptRaw("/releases", 200, "[{\"draft\":false,\"prerelease\":false,\"tag_name\":130}]",
                          "application/json");
    const AppUpdateInfo unreadable = server.Check();
    CHECK_FALSE(unreadable.Ok);
    CHECK(unreadable.Error == "Update check failed: unexpected GitHub response shape.");
    server.http.ScriptRaw("/releases", 200, Listing({Full("v1.3.0")}), "application/json");
    CHECK(Offers(server.Check(), "v1.3.0"));
    CHECK(server.http.RequestCount("/releases") == 6);
}

TEST_CASE("update request: a redirect is followed, and the listing it leads to is judged") {
    ListingServer server;
    httplib::Headers location;
    location.emplace("Location", server.Url("/moved"));
    server.http.ScriptRaw("/releases", 302, "", "text/plain", "GET", location);
    server.http.ScriptRaw("/moved", 200, Listing({Full("v1.3.0")}), "application/json");
    CHECK(Offers(server.Check(), "v1.3.0"));
    CHECK(server.http.RequestCount("/moved") == 1);
    // What a redirect can do is bounded by the judging step: an installer address outside the
    // repository on github.com is never offered, wherever the listing came from.
}

TEST_CASE("update request: an answer cut off inside its body is a failed check") {
    ListingServer server;
    const std::string full = Listing({Full("v1.3.0")});
    server.http.ScriptCutOff("/releases", 200, full.substr(0, full.size() / 2));
    AppUpdateInfo info;
    REQUIRE_NOTHROW(info = server.Check());
    CHECK_FALSE(info.Ok);
    CHECK_FALSE(info.UpdateAvailable);
    CHECK(info.Error.rfind("Update check failed", 0) == 0);
    CHECK(info.InstallerAsset.DownloadUrl.empty());
}

TEST_CASE("update request: an answer over the size limit is cut off while it arrives") {
    ListingServer server;
    const std::size_t limit = smatchet::app_update::internal::kMaxReleaseListingBytes;
    // A valid listing padded past the limit: only the size can be what refuses it.
    nlohmann::json release = Full("v1.3.0");
    release["body"] = std::string(limit, 'x');
    server.http.ScriptRaw("/releases", 200, Listing({release}), "application/json");
    AppUpdateInfo info;
    REQUIRE_NOTHROW(info = server.Check());
    CHECK_FALSE(info.Ok);
    CHECK_FALSE(info.UpdateAvailable);
    CHECK(info.Error == "Update check failed: GitHub response exceeds the maximum allowed size.");
}

TEST_CASE("update request: nobody listening is a failed check") {
    ListingServer server;
    server.http.StopListening();
    AppUpdateInfo info;
    REQUIRE_NOTHROW(info = server.Check());
    CHECK_FALSE(info.Ok);
    CHECK_FALSE(info.UpdateAvailable);
    CHECK(info.Error.rfind("Update check failed: ", 0) == 0);
    CHECK(info.CurrentVersion == kCurrent);
}

#if defined(_WIN32)
// ---- Windows: the download and the launch ----

namespace {

using smatchet::app_update::internal::DownloadInstallerFile;
using smatchet::app_update::internal::VerifyAndLaunchInstaller;

// A file name of its own under the temporary directory, removed on the way out.
class TempInstallerPath {
  public:
    explicit TempInstallerPath(const wchar_t* name) {
        wchar_t folder[MAX_PATH + 1] = {};
        const DWORD length = GetTempPathW(MAX_PATH + 1, folder);
        REQUIRE(length > 0);
        REQUIRE(length <= MAX_PATH);
        path_ = std::wstring(folder, length) + L"smatchet-r8-" + std::to_wstring(GetCurrentProcessId()) + L"-" + name;
        DeleteFileW(path_.c_str());
    }
    ~TempInstallerPath() { DeleteFileW(path_.c_str()); }
    TempInstallerPath(const TempInstallerPath&) = delete;
    TempInstallerPath& operator=(const TempInstallerPath&) = delete;
    const std::wstring& Get() const { return path_; }
    bool Exists() const { return GetFileAttributesW(path_.c_str()) != INVALID_FILE_ATTRIBUTES; }

  private:
    std::wstring path_;
};

bool Never() { return false; }

// A copy of this test program: a real executable that nobody signed.
void CopyThisProgramTo(const std::wstring& target) {
    std::wstring self(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, &self[0], static_cast<DWORD>(self.size()));
    REQUIRE(length > 0);
    REQUIRE(length < self.size());
    self.resize(length);
    REQUIRE(CopyFileW(self.c_str(), target.c_str(), FALSE) != 0);
}

} // namespace

TEST_CASE("installer download: every failure removes the partial file and says why") {
    ListingServer server;
    const std::size_t noLowerCap = smatchet::app_update::kMaxInstallerBytes;

    SUBCASE("the server answers with an error") {
        TempInstallerPath file(L"error.exe");
        server.http.ScriptRaw("/setup.exe", 404, "gone", "text/plain");
        const VoidResult r = DownloadInstallerFile(server.Url("/setup.exe"), file.Get(), kCurrent, Never, noLowerCap);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error() == "Failed to download installer. HTTP 404");
        CHECK_FALSE(file.Exists());
    }
    SUBCASE("the transfer is cut off") {
        TempInstallerPath file(L"cutoff.exe");
        server.http.ScriptCutOff("/setup.exe", 200, std::string(4096, 'M'));
        const VoidResult r = DownloadInstallerFile(server.Url("/setup.exe"), file.Get(), kCurrent, Never, noLowerCap);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().rfind("Failed to download installer.", 0) == 0);
        CHECK_FALSE(file.Exists());
    }
    SUBCASE("nobody is listening") {
        TempInstallerPath file(L"refused.exe");
        server.http.StopListening();
        const VoidResult r = DownloadInstallerFile(server.Url("/setup.exe"), file.Get(), kCurrent, Never, noLowerCap);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().rfind("Failed to download installer.", 0) == 0);
        CHECK_FALSE(file.Exists());
    }
    SUBCASE("the file is larger than the limit") {
        TempInstallerPath file(L"large.exe");
        server.http.ScriptRaw("/setup.exe", 200, std::string(64 * 1024, 'M'), "application/octet-stream");
        const VoidResult r = DownloadInstallerFile(server.Url("/setup.exe"), file.Get(), kCurrent, Never, 1024);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error() == "Update was not applied: the installer is larger than the updater accepts.");
        CHECK_FALSE(file.Exists());
    }
    SUBCASE("the user cancelled before the request") {
        TempInstallerPath file(L"cancelled.exe");
        server.http.ScriptRaw("/setup.exe", 200, "MZ", "application/octet-stream");
        const VoidResult r =
            DownloadInstallerFile(server.Url("/setup.exe"), file.Get(), kCurrent, [] { return true; }, noLowerCap);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error() == "Download cancelled.");
        CHECK_FALSE(file.Exists());
        CHECK(server.http.RequestCount("/setup.exe") == 0);
    }
    SUBCASE("the download ends on a host that is not GitHub's") {
        // The stand-in is such a host: a complete, successful download from it is still refused.
        TempInstallerPath file(L"elsewhere.exe");
        server.http.ScriptRaw("/setup.exe", 200, std::string(2048, 'M'), "application/octet-stream");
        const VoidResult r = DownloadInstallerFile(server.Url("/setup.exe"), file.Get(), kCurrent, Never, noLowerCap);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error() == "Update was not applied: the download was redirected to a host that is not GitHub's.");
        CHECK_FALSE(file.Exists());
        CHECK(server.http.RequestCount("/setup.exe") == 1);
    }
}

TEST_CASE("installer launch: a file that is not the publisher's is removed and never started") {
    smatchet_tests::ScopedEnvVars env;
    env.Clear("SMATCHET_UPDATE_ALLOW_UNSIGNED");
    int launches = 0;
    const smatchet::app_update::internal::InstallerLauncher launch = [&launches](const std::wstring&) {
        ++launches;
        return true;
    };

    SUBCASE("an executable nobody signed") {
        TempInstallerPath file(L"unsigned.exe");
        CopyThisProgramTo(file.Get());
        const VoidResult r = VerifyAndLaunchInstaller(file.Get(), "unsigned.exe", Never, launch);
        REQUIRE_FALSE(r.has_value());
        // Refused for its signature, not because the file could not be read.
        CAPTURE(r.error());
        CHECK(r.error().find("not code-signed") != std::string::npos);
        CHECK(launches == 0);
        CHECK_FALSE(file.Exists());
    }
    SUBCASE("a file that is not an executable at all") {
        TempInstallerPath file(L"text.exe");
        {
            const HANDLE created = CreateFileW(file.Get().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                               FILE_ATTRIBUTE_NORMAL, nullptr); // C-ABI handle
            REQUIRE(created != INVALID_HANDLE_VALUE);
            DWORD written = 0;
            CHECK(WriteFile(created, "not a program", 13, &written, nullptr) != 0);
            CloseHandle(created);
        }
        const VoidResult r = VerifyAndLaunchInstaller(file.Get(), "text.exe", Never, launch);
        REQUIRE_FALSE(r.has_value());
        CAPTURE(r.error());
        CHECK(r.error().find("could not be opened") == std::string::npos); // it was opened, and judged
        CHECK(launches == 0);
        CHECK_FALSE(file.Exists());
    }
    SUBCASE("no file") {
        TempInstallerPath file(L"missing.exe");
        const VoidResult r = VerifyAndLaunchInstaller(file.Get(), "missing.exe", Never, launch);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error() == "Update was not applied: the downloaded installer could not be opened for verification.");
        CHECK(launches == 0);
    }
}

TEST_CASE("installer launch: the variable an older release read to skip the check changes nothing") {
    smatchet_tests::ScopedEnvVars env;
    env.Set("SMATCHET_UPDATE_ALLOW_UNSIGNED", "1");
    int launches = 0;
    TempInstallerPath file(L"unsigned-with-variable.exe");
    CopyThisProgramTo(file.Get());
    const VoidResult r =
        VerifyAndLaunchInstaller(file.Get(), "unsigned-with-variable.exe", Never, [&launches](const std::wstring&) {
            ++launches;
            return true;
        });
    REQUIRE_FALSE(r.has_value());
    CAPTURE(r.error());
    CHECK(r.error().find("not code-signed") != std::string::npos);
    CHECK(launches == 0);
    CHECK_FALSE(file.Exists());
}

TEST_CASE("installer launch: an accepted file is started once, held open while it starts") {
    // The tests cannot sign a file as the publisher, so the verdict is supplied here; the
    // application always judges by signature (the case above).
    using smatchet::app_update::internal::LaunchInstallerJudgedBy;
    int judged = 0;
    const smatchet::app_update::internal::InstallerJudge accept = [&judged](const std::wstring&, void* heldFile) {
        ++judged;
        CHECK(heldFile != nullptr);
        return std::string();
    };
    TempInstallerPath file(L"accepted.exe");
    CopyThisProgramTo(file.Get());

    SUBCASE("started once, and nothing can rewrite the file meanwhile") {
        int launches = 0;
        bool writableDuringLaunch = true;
        DWORD writeRefusal = ERROR_SUCCESS;
        std::wstring launchedPath;
        const VoidResult r = LaunchInstallerJudgedBy(
            file.Get(), "accepted.exe", Never,
            [&launches, &writableDuringLaunch, &writeRefusal, &launchedPath](const std::wstring& path) {
                ++launches;
                launchedPath = path;
                const HANDLE writer =
                    CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr); // C-ABI handle
                writeRefusal = GetLastError();
                writableDuringLaunch = writer != INVALID_HANDLE_VALUE;
                if (writableDuringLaunch) {
                    CloseHandle(writer);
                }
                return true;
            },
            accept);
        CHECK(r.has_value());
        CHECK(judged == 1);
        CHECK(launches == 1);
        CHECK(launchedPath == file.Get());
        CHECK_FALSE(writableDuringLaunch);
        CHECK(writeRefusal == ERROR_SHARING_VIOLATION); // refused because the updater holds it, nothing else
        CHECK(file.Exists());
    }
    SUBCASE("a launch that fails is reported") {
        const VoidResult r = LaunchInstallerJudgedBy(
            file.Get(), "accepted.exe", Never, [](const std::wstring&) { return false; }, accept);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error() == "Failed to launch downloaded installer.");
    }
    SUBCASE("cancelled while the file was being verified: removed, not started") {
        int launches = 0;
        const VoidResult r = LaunchInstallerJudgedBy(
            file.Get(), "accepted.exe", [] { return true; },
            [&launches](const std::wstring&) {
                ++launches;
                return true;
            },
            accept);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error() == "Download cancelled.");
        CHECK(launches == 0);
        CHECK_FALSE(file.Exists());
    }
    SUBCASE("a refused file is removed and never started, with the judge's reason") {
        int launches = 0;
        const VoidResult r = LaunchInstallerJudgedBy(
            file.Get(), "accepted.exe", Never,
            [&launches](const std::wstring&) {
                ++launches;
                return true;
            },
            [](const std::wstring&, void*) { return std::string("refused for the test"); });
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error() == "refused for the test");
        CHECK(launches == 0);
        CHECK_FALSE(file.Exists());
    }
    SUBCASE("without a judge nothing is started") {
        int launches = 0;
        const VoidResult r = LaunchInstallerJudgedBy(
            file.Get(), "accepted.exe", Never,
            [&launches](const std::wstring&) {
                ++launches;
                return true;
            },
            smatchet::app_update::internal::InstallerJudge());
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error() == "Update was not applied: the downloaded installer could not be verified.");
        CHECK(launches == 0);
        CHECK_FALSE(file.Exists());
    }
}
#endif
