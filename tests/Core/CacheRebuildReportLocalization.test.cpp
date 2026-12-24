// CacheRebuildReportLocalization tests (#2591) — with the UI in French, the local-database repair and recreate
// toasts, the sync toast and several Preferences > General strings stayed English.
//
// Pins three things: the English text of the repair and recreate reports is unchanged (the `cache.recreate` command
// and the log still use it); the localized strings resolve to French under fr-FR, with the call-site fallback and the
// table's English column both equal to the pure header's English default; and the rows added for the other strings
// resolve by key or by English source, whichever way their call site looks them up.

#include "SmatchetLocalization.h"
#include "Sync/CacheRecreateReportPure.h"
#include "Sync/CacheRecreateReportText.h"
#include "Sync/CacheRecreatingMessage.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <string>

using smatchet::sync::CacheRebuildReportStrings;
using smatchet::sync::CacheRecreateOutcome;
using smatchet::sync::CacheRecreateStartRefusal;
using smatchet::sync::CacheRepairStartRefusal;
using smatchet::sync::DescribeCacheRecreateFailure;
using smatchet::sync::DescribeCacheRecreateOutcomeLocalized;
using smatchet::sync::DescribeCacheRepairFailure;
using smatchet::sync::DescribeCacheRepairSuccess;
using smatchet::sync::LocalizedCacheRebuildReportStrings;

namespace {

struct LanguageResetGuard {
    ~LanguageResetGuard() { SmatchetLocalization::SetLanguageWithoutOverrides("en-US"); }
};

const char* const kSentinel = "<<UNRESOLVED-FALLBACK>>";

std::string Tr(const char* key) { return SmatchetLocalization::T(key, kSentinel); }

std::string BySource(const std::string& english) { return SmatchetLocalization::TranslateSource(english.c_str()); }

CacheRecreateOutcome RepairedOutcome() {
    CacheRecreateOutcome outcome;
    outcome.Ok = true;
    outcome.Repaired = true;
    outcome.RecoveredRows = 3;
    return outcome;
}

} // namespace

TEST_CASE("Cache rebuild report: the English wording is unchanged") {
    CacheRecreateOutcome repaired = RepairedOutcome();
    CHECK(DescribeCacheRepairSuccess(repaired) ==
          "Local database repaired: 3 queued item(s) carried over; refreshing issues.");
    repaired.IncompleteTables.push_back("pending_creates");
    repaired.IncompleteTables.push_back("pending_actions");
    CHECK(DescribeCacheRepairSuccess(repaired) ==
          "Local database repaired: 3 queued item(s) carried over; refreshing issues. Could not read part of: "
          "pending_creates, pending_actions.");

    CHECK(DescribeCacheRepairFailure(false, "busy.") == "Local cache was not repaired: busy.");
    CHECK(DescribeCacheRepairFailure(true, "disk full.") ==
          "The damaged local cache was moved aside, but the new database could not be set up: disk full.");
    CHECK(DescribeCacheRecreateFailure(false, "in use.") == "Local cache was not recreated: in use.");
    CHECK(DescribeCacheRecreateFailure(true, "disk full.") ==
          "Local cache was wiped (cached issues and queued offline edits are gone) but the new database could not be "
          "set up: disk full. Run sync.full or restart to refill it.");
}

TEST_CASE("Cache rebuild report: a translation that lost its placeholder still shows the value") {
    CacheRebuildReportStrings strings;
    strings.RecreateNotDone = "Not recreated.";
    CHECK(DescribeCacheRecreateFailure(false, "in use.", strings) == "Not recreated. in use.");
    strings.RepairSucceeded = "Repaired: {rows} rows, {rows} again.";
    CHECK(DescribeCacheRepairSuccess(RepairedOutcome(), strings) == "Repaired: 3 rows, {rows} again.");
}

TEST_CASE("Cache rebuild report: under en-US the localized strings are the English defaults") {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguageWithoutOverrides("en-US");
    const CacheRebuildReportStrings english;
    const CacheRebuildReportStrings localized = LocalizedCacheRebuildReportStrings();
    CHECK(localized.RepairSucceeded == english.RepairSucceeded);
    CHECK(localized.RepairIncomplete == english.RepairIncomplete);
    CHECK(localized.RepairNotDone == english.RepairNotDone);
    CHECK(localized.RepairMovedAside == english.RepairMovedAside);
    CHECK(localized.RecreateNotDone == english.RecreateNotDone);
    CHECK(localized.RecreateWiped == english.RecreateWiped);
}

TEST_CASE("Cache rebuild report: under fr-FR the repair and recreate toasts are French") {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguageWithoutOverrides("fr-FR");

    SUBCASE("each table row's English column is the pure header's default") {
        // TranslateSource finds a row by its English column, so a French result proves the two are the same text.
        const CacheRebuildReportStrings english;
        CHECK(BySource(english.RepairSucceeded) == Tr("toast.local_db_repaired"));
        CHECK(BySource(english.RepairIncomplete) == Tr("toast.local_db_repaired_incomplete"));
        CHECK(BySource(english.RepairNotDone) == Tr("toast.local_db_not_repaired"));
        CHECK(BySource(english.RepairMovedAside) == Tr("toast.local_db_repair_moved_aside"));
        CHECK(BySource(english.RecreateNotDone) == Tr("toast.local_db_not_recreated"));
        CHECK(BySource(english.RecreateWiped) == Tr("toast.local_db_wiped_not_set_up"));
    }

    SUBCASE("repair success") {
        CacheRecreateOutcome repaired = RepairedOutcome();
        const CacheRebuildReportStrings strings = LocalizedCacheRebuildReportStrings();
        CHECK(DescribeCacheRepairSuccess(repaired, strings) ==
              u8"Base locale réparée : 3 élément(s) en file reporté(s) ; actualisation des tickets.");
        repaired.IncompleteTables.push_back("pending_actions");
        CHECK(DescribeCacheRepairSuccess(repaired, strings) ==
              u8"Base locale réparée : 3 élément(s) en file reporté(s) ; actualisation des tickets. Impossible de "
              u8"lire une partie de : pending_actions.");
    }

    SUBCASE("failures keep the error detail") {
        CacheRecreateOutcome outcome;
        outcome.Error = "disk I/O error";
        outcome.Repaired = true;
        CHECK(DescribeCacheRecreateOutcomeLocalized(outcome) ==
              u8"La base locale n'a pas été réparée : disk I/O error");
        outcome.Wiped = true;
        CHECK(DescribeCacheRecreateOutcomeLocalized(outcome) ==
              u8"La base locale endommagée a été mise de côté, mais la nouvelle base n'a pas pu être créée : disk I/O "
              u8"error");
        outcome.Repaired = false;
        outcome.Wiped = false;
        CHECK(DescribeCacheRecreateOutcomeLocalized(outcome) ==
              u8"La base locale n'a pas été recréée : disk I/O error");
        outcome.Wiped = true;
        const std::string wiped = DescribeCacheRecreateOutcomeLocalized(outcome);
        CHECK(wiped.find(u8"La base locale a été effacée") == 0);
        CHECK(wiped.find(": disk I/O error Lancez sync.full") != std::string::npos);
        outcome.Ok = true;
        CHECK(DescribeCacheRecreateOutcomeLocalized(outcome).empty());
    }

    SUBCASE("the recreate-with-leftover toast") {
        CHECK(Tr("toast.local_db_recreated_leftover") == u8"Base locale recréée ; actualisation des tickets. ");
    }

    SUBCASE("every start refusal has a French row under its exact English text") {
        // The toasts show these as the refusal returned them and translate them by their English source.
        const std::string refusals[] = {
            CacheRecreateStartRefusal(true, false, false),
            CacheRecreateStartRefusal(false, true, false),
            CacheRecreateStartRefusal(false, false, true),
            CacheRecreateStartRefusal(false, false, false, false, true),
            CacheRecreateStartRefusal(false, false, false, false, false, true),
            CacheRecreateStartRefusal(false, false, false, true),
            CacheRepairStartRefusal(false, false, false, false, false, false, false),
            // AppController::StartReopenLocalCache's own refusals.
            "The local cache is already open.",
            "The local cache is busy; try again in a moment.",
        };
        for (const std::string& refusal : refusals) {
            CAPTURE(refusal);
            REQUIRE_FALSE(refusal.empty());
            CHECK(BySource(refusal) != refusal);
        }
        CHECK(BySource(CacheRepairStartRefusal(false, false, false, false, false, false, false)) ==
              u8"Aucun dommage n'a été signalé pour le cache local : il n'y a rien à réparer.");
    }
}

TEST_CASE("#2591 sync toast and Preferences > General strings resolve to French under fr-FR") {
    LanguageResetGuard restore;

    SUBCASE("the sync-complete toast, English unchanged") {
        SmatchetLocalization::SetLanguageWithoutOverrides("en-US");
        CHECK(std::string(SmatchetLocalization::Format(
                  "toast.sync_complete_count", "Synchronized %zu issues successfully.",
                  static_cast<std::size_t>(21))) == "Synchronized 21 issues successfully.");
        SmatchetLocalization::SetLanguageWithoutOverrides("fr-FR");
        CHECK(std::string(SmatchetLocalization::Format(
                  "toast.sync_complete_count", "Synchronized %zu issues successfully.",
                  static_cast<std::size_t>(21))) == u8"21 tickets synchronisés avec succès.");
    }

    SmatchetLocalization::SetLanguageWithoutOverrides("fr-FR");

    SUBCASE("section save hints") {
        CHECK(Tr("prefs.save_hint.immediate") == u8"Les modifications s'appliquent immédiatement.");
        CHECK(Tr("prefs.save_hint.save_and_sync") ==
              u8"Les modifications de cette section s'appliquent après « Enregistrer et synchroniser ».");
        CHECK(Tr("prefs.save_hint.autosave") == u8"Les modifications sont enregistrées automatiquement.");
        CHECK(Tr("prefs.save_hint.restart") == u8"Les modifications prennent effet après un redémarrage.");
        CHECK(Tr("prefs.save_hint.explicit_save") ==
              u8"Utilisez le bouton « Enregistrer » de cette section pour appliquer.");
        CHECK(Tr("prefs.save_hint.annotate_detached") ==
              u8"Les modifications s'enregistrent dès que vous terminez la saisie d'un champ.");
    }

    SUBCASE("settings search box") {
        CHECK(Tr("prefs.search.hint") == u8"Rechercher dans les paramètres...");
        CHECK(Tr("prefs.search.clear") == u8"Effacer la recherche");
    }

    SUBCASE("slider value format keeps its specifier") {
        // SliderInt hands the format to TranslateSourceAsFormat, which drops a translation whose specifiers differ.
        CHECK(std::string(SmatchetLocalization::TranslateSourceAsFormat("%d days")) == u8"%d jours");
    }

    SUBCASE("Updates and Storage widgets, looked up by their English source") {
        CHECK(BySource("Check for updates automatically") == u8"Rechercher automatiquement les mises à jour");
        CHECK(BySource("Include prerelease builds") == u8"Inclure les préversions");
        CHECK(BySource("Check for Updates Now") == u8"Rechercher les mises à jour maintenant");
        CHECK(BySource("(checking...)") == u8"(vérification...)");
        CHECK(BySource("Clear skipped version") == u8"Effacer la version ignorée");
        CHECK(BySource("Storage mode") == u8"Mode de stockage");
        CHECK(BySource("Restart Smatchet now") == u8"Redémarrer Smatchet maintenant");
        CHECK(BySource("(spawns a new instance and exits this one)") ==
              u8"(lance une nouvelle instance et ferme celle-ci)");
        CHECK(std::string(SmatchetLocalization::TranslateSourceAsFormat("Skipped version: %s")) ==
              u8"Version ignorée : %s");
        CHECK(std::string(SmatchetLocalization::TranslateSourceAsFormat("GitHub release repo: %s")) ==
              u8"Dépôt des versions GitHub : %s");
        CHECK(std::string(SmatchetLocalization::TranslateSourceAsFormat("Current writable directory: %s")) ==
              u8"Dossier inscriptible actuel : %s");
        CHECK(std::string(SmatchetLocalization::TranslateSourceAsFormat("Marker file: %s")) ==
              u8"Fichier marqueur : %s");
    }
}

TEST_CASE("Cache unavailable hints: they name the Preferences page that holds the local database (#2605)") {
    // The hints once pointed at a "Local data" tab that no longer exists, under a "Settings" menu the app never had.
    // They name the rail category and the section exactly as the Preferences window renders them, in each language.
    LanguageResetGuard reset;
    const char* const keys[] = {"offline.cache_session_only", "offline.cache_unavailable",
                                "fieldedit.cache_unavailable"};

    SmatchetLocalization::SetLanguageWithoutOverrides("en-US");
    const std::string englishPath =
        std::string("Preferences -> ") + BySource("General") + " -> " + BySource("Local database") + ".";
    CHECK(englishPath == "Preferences -> General -> Local database.");
    const std::string sessionOnly =
        smatchet::sync::CacheEnqueueBlockedMessage(smatchet::persistence::CacheEnqueueBlock::SessionOnly);
    CHECK(sessionOnly.find(englishPath) != std::string::npos);
    CHECK(sessionOnly.find("Local data.") == std::string::npos);
    CHECK(sessionOnly.find("Settings ->") ==
          std::string::npos); // there is no Settings menu; Preferences is under Tools

    SmatchetLocalization::SetLanguageWithoutOverrides("fr-FR");
    const std::string frenchPath =
        std::string(u8"Préférences -> ") + BySource("General") + " -> " + BySource("Local database") + ".";
    CHECK(frenchPath == u8"Préférences -> Général -> Base locale.");
    for (const char* key : keys) {
        CAPTURE(key);
        const std::string text = Tr(key);
        CHECK(text != kSentinel);
        CHECK(text.find(frenchPath) != std::string::npos);
        CHECK(text.find(u8"Paramètres ->") == std::string::npos);
        CHECK(text.find(u8"Données locales") == std::string::npos);
    }
    CHECK(smatchet::sync::CacheEnqueueBlockedMessage(smatchet::persistence::CacheEnqueueBlock::SessionOnly) ==
          Tr("offline.cache_session_only"));
}
