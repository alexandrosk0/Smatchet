// The credential fields of Preferences (UIB-19): a stored token of any length comes back from load and save as it was,
// and closing the window leaves none of it in the fields. Linked into SmatchetCommandsTests.

#include <doctest/doctest.h>

#include "../../Source/Core/src/Ui/TrackerCredentialDraft.h"

#include "ConfigManager.h"
#include "SecureClear.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetSecretInput.h"

#include "imgui.h"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

using namespace SmatchetPreferencesUiDetail;

namespace {

const std::string kLongToken(2048, 'k');

// Every byte of the memory `s` owns, past its end too.
bool HoldsOnlyZeros(const std::string& s) {
    const volatile char* const bytes = s.data();
    for (std::size_t i = 0; i < s.capacity(); ++i) {
        if (bytes[i] != '\0') {
            return false;
        }
    }
    return true;
}

std::unique_ptr<UiDrawSession> SessionWithLongSecrets() {
    auto d = std::make_unique<UiDrawSession>();
    TrackerConfig& cfg = d->cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "first.atlassian.net";
    cfg.Email = std::string(200, 'm') + "@example.test";
    cfg.ApiToken = kLongToken + "1";
    cfg.PlaneUrl = "https://plane.example.test";
    cfg.PlaneWorkspaceSlug = "team";
    cfg.PlaneApiKey = kLongToken + "2";
    cfg.GitHubPat = kLongToken + "3";
    cfg.LinearApiKey = kLongToken + "4";
    JiraBackendInstance first;
    first.Domain = cfg.Domain;
    first.Email = cfg.Email;
    first.ApiToken = cfg.ApiToken;
    JiraBackendInstance second;
    second.Domain = "second.atlassian.net";
    second.Email = "b@example.test";
    second.ApiToken = kLongToken + "5";
    cfg.JiraBackends = {first, second};
    return d;
}

} // namespace

TEST_CASE("Preferences credentials: a 2 kB token survives load, no edit and save") {
    const auto d = SessionWithLongSecrets();
    LoadTrackerCredentialDraft(*d);
    CHECK_FALSE(TrackerPrefsFieldsDiffer(*d)); // nothing was edited, so nothing may read as changed
    CHECK_FALSE(TrackerConnectionDiffers(*d, d->trackerConnectionLoaded));

    TrackerConfig saved = d->cfg;
    CopyTrackerDraftToConfig(*d, saved);
    CHECK(saved.ApiToken == d->cfg.ApiToken);
    CHECK(saved.Email == d->cfg.Email);
    CHECK(saved.PlaneApiKey == d->cfg.PlaneApiKey);
    CHECK(saved.GitHubPat == d->cfg.GitHubPat);
    CHECK(saved.LinearApiKey == d->cfg.LinearApiKey);
    REQUIRE(saved.JiraBackends.size() == 2);
    CHECK(saved.JiraBackends[0].ApiToken == d->cfg.ApiToken);
    CHECK(saved.JiraBackends[1].ApiToken == kLongToken + "5");
}

TEST_CASE("Preferences credentials: an edit at the end of a long token is an edit") {
    const auto d = SessionWithLongSecrets();
    LoadTrackerCredentialDraft(*d);
    SUBCASE("the first site's token") {
        d->tokenBuf.back() = 'x';
        CHECK(TrackerConnectionDiffers(*d, d->trackerConnectionLoaded));
    }
    SUBCASE("an extra site's token") {
        d->extraJiraRows[0].token.back() = 'x';
        CHECK_FALSE(TrackerConnectionDiffers(*d, d->trackerConnectionLoaded)); // not this connection's
    }
    CHECK(TrackerPrefsFieldsDiffer(*d));
}

TEST_CASE("Preferences credentials: closing the window wipes the fields, opening it loads them again") {
    const auto d = SessionWithLongSecrets();
    LoadTrackerCredentialDraft(*d);
    d->mcpAuthTokenBuf = kLongToken;
    REQUIRE_FALSE(HoldsOnlyZeros(d->tokenBuf));
    WipeCredentialDrafts(*d);
    for (const std::string* secret :
         {&d->tokenBuf, &d->planeApiKeyBuf, &d->githubPatBuf, &d->linearApiKeyBuf, &d->mcpAuthTokenBuf}) {
        CHECK(secret->empty());
        CHECK(HoldsOnlyZeros(*secret));
    }
    for (const TrackerConnectionText* text : {&d->trackerConnectionLoaded, &d->trackerConnectionLastFrame}) {
        for (const std::string& field : *text) {
            CHECK(field.empty());
            CHECK(HoldsOnlyZeros(field));
        }
    }
    CHECK(d->extraJiraRows.empty());
    CHECK(d->cfg.ApiToken == kLongToken + "1"); // the settings themselves stay

    LoadTrackerCredentialDraft(*d);
    CHECK(d->tokenBuf == kLongToken + "1");
    CHECK_FALSE(TrackerPrefsFieldsDiffer(*d));
}

TEST_CASE("Preferences credentials: the other copies of the settings are wiped too") {
    TrackerConfig copy;
    const std::vector<std::string*> secrets = {
        &copy.ApiToken,           &copy.PlaneApiKey,      &copy.GitHubPat,         &copy.LinearApiKey,
        &copy.McpAuthToken,       &copy.AiApiKey,         &copy.AiAnthropicApiKey, &copy.AiDeepSeekApiKey,
        &copy.BugReportGitHubPat, &copy.BugReportRelayKey};
    for (std::string* secret : secrets) {
        *secret = kLongToken;
    }
    copy.JiraBackends.resize(1);
    copy.JiraBackends[0].ApiToken = kLongToken;
    WipeSecrets(copy);
    for (const std::string* secret : secrets) {
        CHECK(secret->empty());
        CHECK(HoldsOnlyZeros(*secret));
    }
    CHECK(HoldsOnlyZeros(copy.JiraBackends[0].ApiToken));

#if defined(SMATCHET_WITH_AI)
    const auto d = SessionWithLongSecrets();
    d->assistantPrefsWorking.AiApiKey = kLongToken;
    WipeCredentialDrafts(*d);
    CHECK(d->assistantPrefsWorking.AiApiKey.empty());
    CHECK(d->cfg.PlaneApiKey == kLongToken + "2");
#endif
}

TEST_CASE("Preferences credentials: a saved Jira site stays when its field is refused") {
    const auto d = SessionWithLongSecrets();
    LoadTrackerCredentialDraft(*d);
    d->extraJiraRows[0].domain = "second.atlassian.net@evil.invalid";
    TrackerConfig saved = d->cfg;
    CopyTrackerDraftToConfig(*d, saved);
    REQUIRE(saved.JiraBackends.size() == 2);
    CHECK(saved.JiraBackends[1].Domain == "second.atlassian.net");
    CHECK(saved.JiraBackends[1].ApiToken == kLongToken + "5");
}

TEST_CASE("SecureClear and SecureAssign leave no old text behind") {
    std::string longer = kLongToken;
    longer.resize(3); // the tail is past the end, but still in memory
    smatchet::SecureClear(longer);
    CHECK(longer.empty());
    CHECK(HoldsOnlyZeros(longer));
    std::string shorter = "abc"; // inside the string object itself
    smatchet::SecureClear(shorter);
    CHECK(HoldsOnlyZeros(shorter));
    std::string none;
    smatchet::SecureClear(none);
    CHECK(none.empty());

    std::string reused = kLongToken;
    smatchet::SecureAssign(reused, "new");
    CHECK(reused == "new");
    reused.resize(0);
    CHECK(std::string(reused.data() + 4, 8) == std::string(8, '\0'));
}

TEST_CASE("the secret field keeps all of a long pasted token") {
    ImGuiContext* const previous = ImGui::GetCurrentContext();
    ImGuiContext* const context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.DeltaTime = 1.0f / 60.0f;
    unsigned char* pixels = nullptr;
    int width = 0;
    int height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

    std::string value = "old-";
    bool edited = false;
    const auto frame = [&value, &edited](bool focus) {
        ImGui::NewFrame();
        ImGui::Begin("secret");
        if (focus) {
            ImGui::SetKeyboardFocusHere();
        }
        edited = SmatchetSecretInputText("##token", value) || edited;
        ImGui::End();
        ImGui::EndFrame();
    };
    frame(true);
    frame(false);
    frame(false);
    io.AddKeyEvent(ImGuiKey_End, true); // the focus selected the old text: keep it
    frame(false);
    io.AddKeyEvent(ImGuiKey_End, false);
    frame(false);
    io.AddInputCharactersUTF8(kLongToken.c_str());
    frame(false);
    frame(false);
    CHECK(edited);
    CHECK(value == "old-" + kLongToken);

    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
}
