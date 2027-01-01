#pragma once

// Scalar offline-replay conflict policy. Lives in its own header with zero banned
// includes (no SQLite, no cpr, no ImGui, no nlohmann) so the doctest rig under
// tests/ can exercise the decision without dragging the full LocalCacheManager /
// SQLite / cpr cascade. Sibling of OfflineQueueReplayPolicy.h.
// Scope (ADR-0016): scalar conflict detection is 2-way on DISPLAY values — `base`
// (the persisted pre-edit display string) vs `theirs` (the re-fetched display
// string). The queued payload ("mine") is in backend format (account / transition
// ids, ADF) and plays no part in that comparison. Only a plain text, number or date
// field also compares it with `theirs`, in OfflineQueueService::ServerHoldsQueuedValue.
// An edit that was being sent when the app was killed carries the value it leaves
// behind, which OfflineQueueService::SentValueArrived compares with `theirs`.

#include "Sha256.h"
#include "Sync/RemoteVersionPure.h"

#include <cstddef>
#include <string>

namespace OfflineFieldConflictPolicy {

/// Index of the first non-whitespace char (or size()). ASCII whitespace only —
/// matches the trim semantics the rest of the offline queue uses.
inline std::size_t FirstNonWhitespaceIndex(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) {
        ++i;
    }
    return i;
}

/// Index one past the last non-whitespace char (or 0 for an all-whitespace string).
inline std::size_t LastNonWhitespaceEnd(const std::string& s) {
    std::size_t end = s.size();
    while (end > 0) {
        const char c = s[end - 1];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            --end;
        } else {
            break;
        }
    }
    return end;
}

/// Whitespace-trimmed copy (leading + trailing ASCII whitespace stripped).
inline std::string TrimWhitespace(const std::string& s) {
    const std::size_t b = FirstNonWhitespaceIndex(s);
    const std::size_t e = LastNonWhitespaceEnd(s);
    return (b < e) ? s.substr(b, e - b) : std::string();
}

/// True when the server's current display value (`theirs`) differs from the
/// pre-edit display value the user looked at (`base`), after a whitespace trim on
/// both sides — i.e. the server moved since the user made the edit, so an offline
/// replay would silently overwrite a concurrent change and we must ask first.
/// An empty `base` (no reference captured — legacy rows, fields introduced before
/// capture) returns false: we can't ask about a divergence we have no reference
/// for. Documented residue (ADR-0016), not a silent overwrite of a *detected*
/// change.
inline bool ServerMovedFromBase(const std::string& base, const std::string& theirs) {
    const std::string baseTrimmed = TrimWhitespace(base);
    if (baseTrimmed.empty()) {
        return false;
    }
    return baseTrimmed != TrimWhitespace(theirs);
}

/// True when two scalar values are the same value: equal once trimmed, or two date-time stamps of one instant
/// (a tracker may return the stamp we wrote in another zone, which is not a change).
inline bool SameFieldValue(const std::string& a, const std::string& b) {
    return smatchet::sync::IsSameRemoteVersion(TrimWhitespace(a), TrimWhitespace(b));
}

/// Presence-aware scalar move detection (ADR-0016). When `hasBase` is true the base was CAPTURED
/// — even a blank base is a real reference, so a server value that differs from it (including
/// blank→non-blank) is a move worth asking about. When `hasBase` is false there is no reference
/// (legacy / no-base rows) and detection is suppressed (last-write-wins residue). This is the
/// correct entry point for the offline replay gate, which knows presence via `HasOriginalValue`;
/// the emptiness-keyed `ServerMovedFromBase` above stays for callers without a presence flag.
inline bool ServerMovedFromCapturedBase(bool hasBase, const std::string& base, const std::string& theirs) {
    if (!hasBase) {
        return false;
    }
    return !SameFieldValue(base, theirs);
}

/// Whether a recorded scalar conflict's `mine` text is the user's queued value, so the dialog may show it. A
/// context says so itself (`hasFlag` / `flag`: its `mineKnown` member). One written before that member existed
/// used the pre-edit value when the queued one could not be described, so there a `mine` equal to `base` is not
/// trusted: at worst the dialog says the value cannot be shown, and Use Mine still sends the queued edit.
inline bool RecordedMineIsQueuedValue(bool hasFlag, bool flag, bool hasBase, const std::string& base,
                                      const std::string& mine) {
    if (hasFlag) {
        return flag;
    }
    return !hasBase || mine != base;
}

/// Tells one queued edit from another: a hash of its site, issue, field and payload.
inline std::string QueuedEditKey(const std::string& site, const std::string& issue, const std::string& field,
                                 const std::string& payload) {
    return smatchet::hashing::Sha256Hex(site + '\n' + issue + '\n' + field + '\n' + payload);
}

/// The base stored with a resolution kept from a Cancel: which queued edit it was typed for (`editKey`, one line)
/// and what the field held when it opened (`seed`).
inline std::string KeptResolutionBase(const std::string& editKey, const std::string& seed) {
    return "edit:" + editKey + "\n" + seed;
}

/// Whether a kept resolution with this `base` belongs to the conflict that now opens. A queue id alone does not
/// say so: a recreated cache gives the same ids out again. A base without an edit key is the seed alone (an older
/// build wrote it). It counts when it is not empty, against the seed or against `untrustedMine`, the text such a
/// build opened with where this one opens empty (RecordedMineIsQueuedValue). An empty one fits any conflict that
/// opens empty, so it proves nothing.
inline bool KeptResolutionBelongs(const std::string& base, const std::string& editKey, const std::string& seed,
                                  const std::string& untrustedMine) {
    if (base == KeptResolutionBase(editKey, seed)) {
        return true;
    }
    return !base.empty() && (base == seed || base == untrustedMine);
}

} // namespace OfflineFieldConflictPolicy
