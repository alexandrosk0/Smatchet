// CacheEnqueueBlockedMessage tests (#2605) — the session-only refusal (and the two "cache unavailable" failures that
// share its hint) pointed at a Preferences "Local data" tab that no longer exists: the cache controls, Retry
// included, live under Preferences > General > Local database. Pins the English hint of the session-only refusal.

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

} // namespace

TEST_CASE("Cache enqueue refusal: the session-only hint names Preferences > General > Local database") {
    LanguageResetGuard restore;
    SmatchetLocalization::SetLanguage("en-US");
    const std::string message = CacheEnqueueBlockedMessage(CacheEnqueueBlock::SessionOnly);
    CHECK(Contains(message, "Settings -> Preferences -> General -> Local database."));
    CHECK_FALSE(Contains(message, "Local data."));
    // Under en-US the key resolves to this call-site fallback; the table's EN/FR rows are a follow-up of #2605.
    CHECK(CacheEnqueueBlockedMessage(CacheEnqueueBlock::None).empty());
}
