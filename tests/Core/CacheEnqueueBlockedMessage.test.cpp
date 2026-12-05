// CacheEnqueueBlockedMessage tests (#2605) — the session-only refusal (and the two "cache unavailable" failures that
// share its hint) pointed at a Preferences "Local data" tab that no longer exists: the cache controls, Retry
// included, live under Preferences > General > Local database. Pins the hint, in English and in French, both for the
// call-site fallback and for the table row the key resolves to.

#include "Persistence/LocalCacheStatusPure.h"
#include "SmatchetLocalization.h"
#include "Sync/CacheRecreatingMessage.h"

#include <doctest/doctest.h>

#include <string>

using smatchet::persistence::CacheEnqueueBlock;
using smatchet::sync::CacheEnqueueBlockedMessage;

namespace {

struct LanguageResetGuard {
    ~LanguageResetGuard() { SmatchetLocalization::SetLanguage("en-US"); }
};

bool Contains(const std::string& text, const char* needle) { return text.find(needle) != std::string::npos; }

const char* const kUnavailableKeys[] = {"offline.cache_unavailable", "fieldedit.cache_unavailable"};

} // namespace

TEST_CASE("Cache enqueue refusal: the session-only hint names Preferences > General > Local database") {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguage("en-US");
    const std::string message = CacheEnqueueBlockedMessage(CacheEnqueueBlock::SessionOnly);
    CHECK(Contains(message, "Settings -> Preferences -> General -> Local database."));
    CHECK_FALSE(Contains(message, "Local data."));
    // Under en-US a key resolves to its call-site fallback, so the table rows are pinned by the fr-FR case below.
    CHECK(CacheEnqueueBlockedMessage(CacheEnqueueBlock::None).empty());
}

TEST_CASE("Cache enqueue refusal: under fr-FR the hint names Général > Base de données locale") {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguage("fr-FR");
    const std::string message = CacheEnqueueBlockedMessage(CacheEnqueueBlock::SessionOnly);
    CHECK(Contains(message, u8"Paramètres -> Préférences -> Général -> Base de données locale."));
    CHECK_FALSE(Contains(message, u8"Données locales"));
    for (const char* key : kUnavailableKeys) {
        const std::string text = SmatchetLocalization::T(key, "<<UNRESOLVED-FALLBACK>>");
        CHECK_MESSAGE(Contains(text, u8"Paramètres -> Préférences -> Général -> Base de données locale."), key);
        CHECK_MESSAGE(!Contains(text, u8"Données locales"), key);
    }
}
