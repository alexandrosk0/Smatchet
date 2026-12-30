#include "Sync/TrackerAccountService.h"

#include "CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "ITrackerBackend.h"
#include "ITrackerBackendFactory.h"
#include "LinearAccount.h"
#include "LocalCacheManager.h"
#include "Logger.h"
#include "StringUtil.h"

#include <exception>
#include <memory>
#include <unordered_set>
#include <utility>
#include <vector>

namespace smatchet {
namespace sync {

bool NeedsAccountIdentification(const TrackerConfig& cfg) {
    if (!EqualsIgnoreCaseAscii(cfg.TrackerType, "Linear")) {
        return false;
    }
    const std::string keyHash = linear_account::KeyHashOf(cfg.LinearApiKey);
    if (keyHash.empty()) {
        return false;
    }
    const linear_account::LinearAccount* const known =
        linear_account::Find(cfg.LinearAccounts, keyHash, cache_keys::LinearApiHost(cfg));
    return known == nullptr || !known->IsIdentified();
}

// Puts the account of `cfg`'s known key at the end of the saved list, where the one used last belongs. Writes only when
// another one is there.
static void NoteAccountInUse(const TrackerConfig& cfg) {
    const std::string keyHash = linear_account::KeyHashOf(cfg.LinearApiKey);
    if (keyHash.empty() || !EqualsIgnoreCaseAscii(cfg.TrackerType, "Linear")) {
        return;
    }
    const std::string host = cache_keys::LinearApiHost(cfg);
    const TrackerConfig saved = ConfigManager::Load(); // the caller's list may be older
    const linear_account::LinearAccount* const last = linear_account::LastIdentified(saved.LinearAccounts, host);
    const linear_account::LinearAccount* const now = linear_account::Find(saved.LinearAccounts, keyHash, host);
    if (now != nullptr && now != last && now->IsIdentified()) {
        (void)ConfigManager::RememberLinearAccount(*now);
    }
}

static linear_account::LinearAccount AccountEntryOf(const TrackerConfig& cfg, const TrackerAccountIdentity& account) {
    linear_account::LinearAccount entry;
    entry.KeyHash = linear_account::KeyHashOf(cfg.LinearApiKey);
    entry.Host = cache_keys::LinearApiHost(cfg);
    entry.WorkspaceHash = linear_account::IdHashOf("workspace", account.WorkspaceId);
    entry.UserHash = linear_account::IdHashOf("user", account.UserId);
    entry.WorkspaceName = account.WorkspaceName;
    entry.WorkspaceUrlName = account.WorkspaceUrlName;
    return entry;
}

bool RememberTrackerAccount(const TrackerConfig& cfg, const TrackerAccountIdentity& account) {
    if (!account.IsKnown()) {
        return false;
    }
    if (!ConfigManager::RememberLinearAccount(AccountEntryOf(cfg, account))) {
        LOG_WARN("TrackerAccountService: the Linear account is known for this run only; it could not be saved.");
    }
    return true;
}

void NoteProbedAccount(const TrackerConfig& cfg, const TrackerAccountIdentity& account) {
    if (!account.IsKnown() || !EqualsIgnoreCaseAscii(cfg.TrackerType, "Linear")) {
        return;
    }
    if (NeedsAccountIdentification(cfg)) {
        (void)RememberTrackerAccount(cfg, account);
        return;
    }
    const linear_account::LinearAccount entry = AccountEntryOf(cfg, account);
    const TrackerConfig saved = ConfigManager::Load(); // the caller's list may be older
    const linear_account::LinearAccount* const known =
        linear_account::Find(saved.LinearAccounts, entry.KeyHash, entry.Host);
    if (known == nullptr || linear_account::IssueUrlPrefix(entry).empty() ||
        known->WorkspaceUrlName == entry.WorkspaceUrlName) {
        return;
    }
    // Only the address may change. A key keeps its workspace and user, so another one is an answer of another server.
    if (known->WorkspaceHash != entry.WorkspaceHash || known->UserHash != entry.UserHash) {
        LOG_WARN("TrackerAccountService: a connection check named another account for the API key; ignored.");
        return;
    }
    LOG_INFO("TrackerAccountService: the Linear workspace of the current API key has a new address.");
    (void)RememberTrackerAccount(cfg, account);
}

std::size_t AdoptProvenLinearWrites(LocalCacheManager& cache, const TrackerConfig& cfg) {
    const linear_account::LinearAccount* const now = linear_account::Find(
        cfg.LinearAccounts, linear_account::KeyHashOf(cfg.LinearApiKey), cache_keys::LinearApiHost(cfg));
    if (!EqualsIgnoreCaseAscii(cfg.TrackerType, "Linear") || now == nullptr || !now->IsIdentified()) {
        return 0;
    }
    NoteAccountInUse(cfg); // every sync runs this, while only one that lacks the account asks for it
    const std::string to = cache_keys::TrackerCacheBackendKey(cfg);
    std::size_t moved = 0;
    std::vector<std::string> marks{cache_keys::QueuedAccountMark(cfg, to)};
    try {
        for (const linear_account::LinearAccount& account : cfg.LinearAccounts) {
            if (linear_account::IsSameUser(*now, account)) {
                marks.push_back(account.KeyHash);
                moved += cache.MoveQueuedRows(cache_keys::UnidentifiedLinearCacheKey(cfg, account.KeyHash), to);
            }
        }
        moved += cache.AdoptProvenFieldEdits(cache_keys::UnprovenLinearCacheKey(cfg), to,
                                             linear_account::IssueUrlPrefix(*now), marks);
    } catch (const std::exception& ex) {
        LOG_WARN("TrackerAccountService: moving queued writes to their account failed: %s", ex.what());
    }
    if (moved > 0) {
        LOG_INFO("TrackerAccountService: %zu queued write(s) belong to the account of the current API key.", moved);
    }
    return moved;
}

void AddProvenLinearRows(LocalCacheManager& cache, const TrackerConfig& cfg, const std::string& cacheKey,
                         std::vector<CachedTicket>& rows) {
    const std::string prefix =
        cache_keys::CacheBackendKeyKind(cacheKey) == "Linear" ? cache_keys::LinearIssueUrlPrefix(cfg) : std::string();
    const std::string older = cache_keys::UnprovenLinearCacheKey(cfg);
    // The address proves the workspace, not the user: only while no other user is known here are the rows theirs.
    if (prefix.empty() || !cache_keys::IsSameLinearSiteIdentified(cfg, older, cacheKey)) {
        return;
    }
    std::unordered_set<std::string> known;
    for (const CachedTicket& row : rows) {
        known.insert(row.id);
    }
    for (CachedTicket& row : cache.GetAllTickets(older)) {
        if (row.GetFieldValue("url").compare(0, prefix.size(), prefix) == 0 && known.count(row.id) == 0) {
            rows.push_back(std::move(row));
        }
    }
}

AccountIdentification TrackerAccountService::Identify(TrackerConfig& cfg, ITrackerBackendFactory& factory) {
    if (!NeedsAccountIdentification(cfg)) {
        NoteAccountInUse(cfg);
        return AccountIdentification::Known;
    }
    std::uint64_t before = 0;
    {
        std::lock_guard<std::mutex> lock(lastMutex_);
        before = lastNumber_;
    }
    std::lock_guard<std::mutex> ask(askMutex_);
    // The caller's list may be older than the file, and another pane may have asked while this one waited.
    cfg.LinearAccounts = ConfigManager::Load().LinearAccounts;
    if (!NeedsAccountIdentification(cfg)) {
        return AccountIdentification::Known;
    }
    const std::string keyHash = linear_account::KeyHashOf(cfg.LinearApiKey);
    const std::string host = cache_keys::LinearApiHost(cfg);
    {
        std::lock_guard<std::mutex> lock(lastMutex_);
        if (lastNumber_ != before && lastKeyHash_ == keyHash && lastHost_ == host) {
            return lastResult_; // it failed a moment ago: do not make every pane wait for its own time-out
        }
    }
    const AccountIdentification result = Ask(cfg, factory);
    if (result != AccountIdentification::Unreachable) {
        cfg.LinearAccounts = ConfigManager::Load().LinearAccounts;
    }
    std::lock_guard<std::mutex> lock(lastMutex_);
    ++lastNumber_;
    lastKeyHash_ = keyHash;
    lastHost_ = host;
    lastResult_ = result;
    return result;
}

AccountIdentification TrackerAccountService::Ask(const TrackerConfig& cfg, ITrackerBackendFactory& factory) {
    /* PILLAR2_WORKER_ONLY */ // est-latency: 300ms - one small Linear request, up to the tracker time-out when offline
    TrackerReachabilityProbeResult probe;
    try {
        const std::unique_ptr<ITrackerBackend> backend = factory.Create(cfg.TrackerType, cfg);
        if (!backend) {
            return AccountIdentification::Unreachable;
        }
        probe = backend->Connectivity().ProbeReachability(cfg);
    } catch (const std::exception& ex) {
        LOG_WARN("TrackerAccountService: asking Linear for the account of the API key failed: %s", ex.what());
        return AccountIdentification::Unreachable;
    }
    if (probe.Kind == TrackerReachabilityProbeKind::TransportDown ||
        probe.Kind == TrackerReachabilityProbeKind::ServiceUnavailable) {
        LOG_INFO("TrackerAccountService: Linear cannot be reached; the API key's account is asked for later.");
        return AccountIdentification::Unreachable;
    }
    if (!RememberTrackerAccount(cfg, probe.Account)) {
        LOG_WARN("TrackerAccountService: Linear did not name the account of the API key.");
        if (probe.Kind == TrackerReachabilityProbeKind::AuthenticatedReachable) { // else the key does not work at all
            ConfigManager::ForgetUnnamedLinearKey(linear_account::KeyHashOf(cfg.LinearApiKey),
                                                  cache_keys::LinearApiHost(cfg));
        }
        return AccountIdentification::Refused;
    }
    LOG_INFO("TrackerAccountService: the Linear API key's account is known now.");
    return AccountIdentification::Known;
}

} // namespace sync
} // namespace smatchet
