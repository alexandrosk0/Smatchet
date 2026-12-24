#include <doctest/doctest.h>

// dev-onboarding-first-run-quickstart, slice 2 — bucket-A coverage of the first-run
// tracker-setup decisions: the "is this install still being set up?" predicate (which
// reuses the already-persisted TrackerConfig::BackendHasBeenReachable latch rather than
// introducing a second flag) and the credential fingerprint that pins a green
// "Test connection" verdict to the exact values that were probed.
#include "TrackerSetupPure.h"

#include <string>

namespace {

TrackerConfig JiraCfg() {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "example.atlassian.net";
    cfg.Email = "dev@example.com";
    cfg.ApiToken = "token-abc";
    return cfg;
}

} // namespace

TEST_CASE("NeedsSetup: fresh install needs setup, verified install does not") {
    TrackerConfig fresh;
    fresh.TrackerType = "Jira";
    CHECK(TrackerSetupPure::NeedsSetup(fresh));

    TrackerConfig ready = JiraCfg();
    ready.BackendHasBeenReachable = true;
    CHECK_FALSE(TrackerSetupPure::NeedsSetup(ready));
}

TEST_CASE("NeedsSetup: credentials present but never reached still needs setup") {
    TrackerConfig cfg = JiraCfg();
    cfg.BackendHasBeenReachable = false;
    CHECK(TrackerSetupPure::NeedsSetup(cfg));
}

TEST_CASE("NeedsSetup: a veteran who wipes a required field falls back into setup") {
    TrackerConfig cfg = JiraCfg();
    cfg.BackendHasBeenReachable = true;
    cfg.ApiToken.clear();
    CHECK(TrackerSetupPure::NeedsSetup(cfg));
}

TEST_CASE("CredentialFieldsComplete: per-backend required fields") {
    SUBCASE("Plane needs url + workspace + key") {
        TrackerConfig cfg;
        cfg.TrackerType = "Plane";
        cfg.PlaneUrl = "https://plane.example.com";
        cfg.PlaneWorkspaceSlug = "acme";
        CHECK_FALSE(TrackerSetupPure::CredentialFieldsComplete(cfg));
        cfg.PlaneApiKey = "plane-key";
        CHECK(TrackerSetupPure::CredentialFieldsComplete(cfg));
    }
    SUBCASE("GitHub needs pat + owner + repo") {
        TrackerConfig cfg;
        cfg.TrackerType = "GitHub";
        cfg.GitHubPat = "ghp_x";
        cfg.GitHubOwner = "acme";
        CHECK_FALSE(TrackerSetupPure::CredentialFieldsComplete(cfg));
        cfg.GitHubRepo = "widgets";
        CHECK(TrackerSetupPure::CredentialFieldsComplete(cfg));
    }
    SUBCASE("Linear accepts either team id or team key") {
        TrackerConfig cfg;
        cfg.TrackerType = "Linear";
        cfg.LinearApiKey = "lin_x";
        CHECK_FALSE(TrackerSetupPure::CredentialFieldsComplete(cfg));
        cfg.LinearTeamKey = "ENG";
        CHECK(TrackerSetupPure::CredentialFieldsComplete(cfg));
    }
    SUBCASE("backend key is normalized, so a lowercased type still resolves") {
        TrackerConfig cfg = JiraCfg();
        cfg.TrackerType = "jira";
        CHECK(TrackerSetupPure::CredentialFieldsComplete(cfg));
    }
}

TEST_CASE("CredentialFingerprint: stable, and moves with the active backend's fields") {
    const TrackerConfig cfg = JiraCfg();
    const std::string fp = TrackerSetupPure::CredentialFingerprint(cfg);
    CHECK(fp.size() == 16);
    CHECK(fp == TrackerSetupPure::CredentialFingerprint(cfg));

    SUBCASE("editing an active-backend credential changes it") {
        TrackerConfig edited = cfg;
        edited.ApiToken = "token-abd";
        CHECK(TrackerSetupPure::CredentialFingerprint(edited) != fp);
    }
    SUBCASE("editing an inactive backend's credential does not") {
        TrackerConfig other = cfg;
        other.PlaneApiKey = "unrelated";
        other.GitHubPat = "unrelated";
        CHECK(TrackerSetupPure::CredentialFingerprint(other) == fp);
    }
    SUBCASE("switching backend changes it even with identical field values") {
        TrackerConfig switched = cfg;
        switched.TrackerType = "GitHub";
        CHECK(TrackerSetupPure::CredentialFingerprint(switched) != fp);
    }
    SUBCASE("field boundaries are delimited, so a shifted split is not a collision") {
        TrackerConfig a = cfg;
        a.Domain = "ab";
        a.Email = "c";
        TrackerConfig b = cfg;
        b.Domain = "a";
        b.Email = "bc";
        CHECK(TrackerSetupPure::CredentialFingerprint(a) != TrackerSetupPure::CredentialFingerprint(b));
    }
    SUBCASE("BackendHasBeenReachable is not a credential and must not perturb the digest") {
        TrackerConfig latched = cfg;
        latched.BackendHasBeenReachable = true;
        CHECK(TrackerSetupPure::CredentialFingerprint(latched) == fp);
    }
}

// Regression: the Save & Sync unlock originally cleared ReadOnlyMode alone, leaving
// NeedsSetup() (and with it the locked main menu + the grid welcome state) still reading
// first-run until the connectivity monitor independently latched the same verdict. Both
// halves must move on the one edge — that pairing is what these cases pin.
TEST_CASE("ApplyVerifiedSaveUnlock: a matching pin clears read-only AND latches reachability") {
    TrackerConfig cfg = JiraCfg();
    cfg.ReadOnlyMode = true;
    std::string pin = TrackerSetupPure::CredentialFingerprint(cfg);
    CHECK(TrackerSetupPure::NeedsSetup(cfg));

    CHECK(TrackerSetupPure::ApplyVerifiedSaveUnlock(cfg, pin));
    CHECK_FALSE(cfg.ReadOnlyMode);
    CHECK(cfg.BackendHasBeenReachable);
    CHECK_FALSE(TrackerSetupPure::NeedsSetup(cfg));
}

// Regression: the pin used to survive the unlock. A user who re-checks "Read-only mode" in the
// same Preferences session and saves again with unchanged credentials would then match the stale
// pin and have their deliberate choice reverted with no cue. The pin is consumed on the edge.
TEST_CASE("ApplyVerifiedSaveUnlock: the pin is one-shot, so a re-enabled read-only mode stands") {
    TrackerConfig cfg = JiraCfg();
    cfg.ReadOnlyMode = true;
    std::string pin = TrackerSetupPure::CredentialFingerprint(cfg);

    CHECK(TrackerSetupPure::ApplyVerifiedSaveUnlock(cfg, pin));
    CHECK(pin.empty());

    // The user re-enables read-only and saves again with the very same credentials.
    cfg.ReadOnlyMode = true;
    CHECK_FALSE(TrackerSetupPure::ApplyVerifiedSaveUnlock(cfg, pin));
    CHECK(cfg.ReadOnlyMode);
}

// The Save & Sync button counts a pending unlock as work through this predicate, so it must agree
// with ApplyVerifiedSaveUnlock exactly: a green probe on an install that already latched
// reachability is NOT a pending save (otherwise the button stays lit all session and every press
// is a no-op "Settings saved").
TEST_CASE("WouldApplyVerifiedSaveUnlock: true only where ApplyVerifiedSaveUnlock would fire") {
    TrackerConfig cfg = JiraCfg();
    cfg.ReadOnlyMode = true;
    const std::string pin = TrackerSetupPure::CredentialFingerprint(cfg);
    CHECK(TrackerSetupPure::WouldApplyVerifiedSaveUnlock(cfg, pin));
    CHECK_FALSE(TrackerSetupPure::WouldApplyVerifiedSaveUnlock(cfg, std::string()));

    TrackerConfig latched = cfg;
    latched.BackendHasBeenReachable = true;
    CHECK_FALSE(TrackerSetupPure::WouldApplyVerifiedSaveUnlock(latched, pin));

    TrackerConfig writable = cfg;
    writable.ReadOnlyMode = false;
    CHECK_FALSE(TrackerSetupPure::WouldApplyVerifiedSaveUnlock(writable, pin));

    TrackerConfig edited = cfg;
    edited.ApiToken = "token-edited-after-the-probe";
    CHECK_FALSE(TrackerSetupPure::WouldApplyVerifiedSaveUnlock(edited, pin));

    std::string mutablePin = pin;
    CHECK(TrackerSetupPure::ApplyVerifiedSaveUnlock(cfg, mutablePin));
}

TEST_CASE("ApplyVerifiedSaveUnlock: refuses every unverified path and mutates nothing") {
    SUBCASE("an empty pin means nothing was probed this session") {
        TrackerConfig cfg = JiraCfg();
        cfg.ReadOnlyMode = true;
        std::string pin;
        CHECK_FALSE(TrackerSetupPure::ApplyVerifiedSaveUnlock(cfg, pin));
        CHECK(cfg.ReadOnlyMode);
        CHECK_FALSE(cfg.BackendHasBeenReachable);
    }
    SUBCASE("editing a credential after the probe invalidates the pin") {
        TrackerConfig cfg = JiraCfg();
        cfg.ReadOnlyMode = true;
        std::string pin = TrackerSetupPure::CredentialFingerprint(cfg);
        cfg.ApiToken = "token-edited-after-the-probe";
        CHECK_FALSE(TrackerSetupPure::ApplyVerifiedSaveUnlock(cfg, pin));
        CHECK(cfg.ReadOnlyMode);
        CHECK_FALSE(cfg.BackendHasBeenReachable);
        // A refused call leaves the pin alone: only the firing edge consumes it.
        CHECK_FALSE(pin.empty());
    }
    SUBCASE("switching backend after the probe invalidates the pin") {
        TrackerConfig cfg = JiraCfg();
        cfg.ReadOnlyMode = true;
        std::string pin = TrackerSetupPure::CredentialFingerprint(cfg);
        cfg.TrackerType = "GitHub";
        cfg.GitHubPat = "ghp_x";
        cfg.GitHubOwner = "acme";
        cfg.GitHubRepo = "widgets";
        CHECK_FALSE(TrackerSetupPure::ApplyVerifiedSaveUnlock(cfg, pin));
        CHECK(cfg.ReadOnlyMode);
        CHECK_FALSE(cfg.BackendHasBeenReachable);
    }
    // Regression: the unlock is documented as FIRST-RUN only but had no first-run condition, so a
    // veteran install (reachability already latched) that ticks "Read-only mode", presses "Test
    // connection" (green → pin set) and then "Save & Sync" had that deliberate write-protection
    // silently cleared. Reachability is the first-run latch, so it also gates the unlock.
    SUBCASE("a veteran install keeps a deliberately enabled read-only mode") {
        TrackerConfig cfg = JiraCfg();
        cfg.BackendHasBeenReachable = true;
        cfg.ReadOnlyMode = true;
        std::string pin = TrackerSetupPure::CredentialFingerprint(cfg);
        CHECK_FALSE(TrackerSetupPure::ApplyVerifiedSaveUnlock(cfg, pin));
        CHECK(cfg.ReadOnlyMode);
        CHECK(cfg.BackendHasBeenReachable);
        // Refused, so the pin is untouched: only the firing edge consumes it.
        CHECK_FALSE(pin.empty());
    }
    SUBCASE("read-only already off: a deliberate read-only session is not silently latched") {
        TrackerConfig cfg = JiraCfg();
        cfg.ReadOnlyMode = false;
        std::string pin = TrackerSetupPure::CredentialFingerprint(cfg);
        CHECK_FALSE(TrackerSetupPure::ApplyVerifiedSaveUnlock(cfg, pin));
        CHECK_FALSE(cfg.BackendHasBeenReachable);
    }
}

// INPUT_UX_AUDIT #76: the disabled Connect / Test connection tooltip names the first blank
// required field. It must agree with CredentialFieldsComplete, or the button would be enabled
// with a field missing (or disabled with nothing to name).
TEST_CASE("FirstMissingCredentialField: names the first blank field per backend, in row order") {
    TrackerConfig jira;
    jira.TrackerType = "Jira";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(jira) == "domain");
    jira.Domain = "example.atlassian.net";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(jira) == "api_token");
    jira.ApiToken = "t";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(jira).empty()); // Email is not required

    TrackerConfig plane;
    plane.TrackerType = "Plane";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(plane) == "plane_url");
    plane.PlaneUrl = "https://plane.example";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(plane) == "plane_workspace");
    plane.PlaneWorkspaceSlug = "ws";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(plane) == "plane_api_key");
    plane.PlaneApiKey = "k";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(plane).empty());

    TrackerConfig gh;
    gh.TrackerType = "GitHub";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(gh) == "github_pat");
    gh.GitHubPat = "p";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(gh) == "github_owner");
    gh.GitHubOwner = "o";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(gh) == "github_repo");
    gh.GitHubRepo = "r";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(gh).empty());

    TrackerConfig linear;
    linear.TrackerType = "Linear";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(linear) == "linear_api_key");
    linear.LinearApiKey = "k";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(linear) == "linear_team");
    linear.LinearTeamId = "id"; // either team id or team key will do
    CHECK(TrackerSetupPure::FirstMissingCredentialField(linear).empty());
    linear.LinearTeamId.clear();
    linear.LinearTeamKey = "ENG";
    CHECK(TrackerSetupPure::FirstMissingCredentialField(linear).empty());
}

TEST_CASE("FirstMissingCredentialField: empty exactly when CredentialFieldsComplete") {
    const char* backends[] = {"Jira", "Plane", "GitHub", "Linear", "jira", ""};
    for (const char* backend : backends) {
        // Every subset of a backend's fields, through one bit per field set.
        for (int mask = 0; mask < 32; ++mask) {
            TrackerConfig cfg;
            cfg.TrackerType = backend;
            const std::string v = "x";
            cfg.Domain = (mask & 1) ? v : std::string();
            cfg.ApiToken = (mask & 2) ? v : std::string();
            cfg.PlaneUrl = (mask & 1) ? v : std::string();
            cfg.PlaneWorkspaceSlug = (mask & 2) ? v : std::string();
            cfg.PlaneApiKey = (mask & 4) ? v : std::string();
            cfg.GitHubPat = (mask & 1) ? v : std::string();
            cfg.GitHubOwner = (mask & 2) ? v : std::string();
            cfg.GitHubRepo = (mask & 4) ? v : std::string();
            cfg.LinearApiKey = (mask & 1) ? v : std::string();
            cfg.LinearTeamId = (mask & 8) ? v : std::string();
            cfg.LinearTeamKey = (mask & 16) ? v : std::string();
            CAPTURE(backend);
            CAPTURE(mask);
            CHECK(TrackerSetupPure::FirstMissingCredentialField(cfg).empty() ==
                  TrackerSetupPure::CredentialFieldsComplete(cfg));
        }
    }
}

// INPUT_UX_AUDIT #83: "Skip for now (read-only)" lifts the first-run menu lock for the session
// without latching BackendHasBeenReachable.
TEST_CASE("FirstRunMenuLocked: locked only before the first connection and before a skip") {
    TrackerConfig cfg;
    CHECK(TrackerSetupPure::FirstRunMenuLocked(cfg, false));
    CHECK_FALSE(TrackerSetupPure::FirstRunMenuLocked(cfg, true));
    CHECK_FALSE(cfg.BackendHasBeenReachable); // the skip is read, never written into cfg
    cfg.BackendHasBeenReachable = true;
    CHECK_FALSE(TrackerSetupPure::FirstRunMenuLocked(cfg, false));
    CHECK_FALSE(TrackerSetupPure::FirstRunMenuLocked(cfg, true));
}

TEST_CASE("ApplyFirstConnection: ends only the read-only mode a first run starts with (#2952)") {
    TrackerConfig cfg;
    cfg.ReadOnlyMode = true;
    SUBCASE("of the first run") {
        cfg.ReadOnlyModeFirstRun = true;
        CHECK(TrackerSetupPure::ApplyFirstConnection(cfg));
        CHECK_FALSE(cfg.ReadOnlyMode);
    }
    SUBCASE("chosen by the user") {
        CHECK_FALSE(TrackerSetupPure::ApplyFirstConnection(cfg));
        CHECK(cfg.ReadOnlyMode);
    }
    CHECK_FALSE(cfg.ReadOnlyModeFirstRun);
    CHECK(cfg.BackendHasBeenReachable);
}
