#pragma once

// LuaScriptConsent — the pure decision core behind the first-run Lua script
// consent gate. A Scripts/*.lua file may only be executed once the user has
// approved that exact content (sha-256 of the bytes; the path is recorded too, but
// the same approved bytes are trusted from any folder — see DecideLuaConsent). A script
// that is new, or whose content changed since approval, is BLOCKED — fail closed
// — so a teammate-shared or silently-dropped script cannot run the app's
// high-privilege Lua bindings (tracker mutations, config, provided HTTP) on the
// next automation job / MCP call / startup hook replay without the user seeing it.
//
// This header holds ONLY pure, side-effect-free logic (no file I/O, no config
// save, no threads) so it is unit-testable off-target and reusable from every
// execution site. LuaScriptLibraryService owns the I/O: reading the script bytes,
// hashing them (Sha256Hex), consulting the persisted approval list, seeding the
// list once on first upgrade, and refusing / prompting per context.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "Sha256.h"

namespace smatchet {
namespace lua_consent {

// One persisted approval: the resolved-or-relative script path plus the sha-256
// (lowercase hex) of the exact bytes that were approved. Persisted in
// TrackerConfig::ApprovedLuaScripts.
struct LuaScriptApproval {
    std::string Path;
    std::string Sha256;
};

// Fingerprint the script bytes. The same bytes that will be handed to the Lua
// loader must be hashed (hash-then-load on one read) so the approval can't be
// bypassed by a time-of-check/time-of-use swap between hashing and execution.
inline std::string FingerprintLuaScript(const std::string& scriptBytes) {
    return smatchet::hashing::Sha256Hex(scriptBytes);
}

// What the Scripting editor held for a script when the user clicked its Approve and run.
struct EditorScriptVersion {
    enum class Kind {
        NotOpen,    // the editor shows another script, or none: the held-back version decides
        LoadedFile, // Sha256 is the fingerprint of the raw file bytes the editor text came from
        SavedText   // the editor wrote SavedBytes to the file itself; hashed on the worker
    };
    Kind Source = Kind::NotOpen;
    std::string ScriptName; // the script the editor shows; may be another spelling of the one clicked
    std::string Sha256;     // empty with LoadedFile: the editor shows the new-file text, so no file matches
    std::string SavedBytes;
};

// The one fingerprint an Approve and run click may approve. Hashes SavedBytes, so call it off the UI
// thread. The editor text itself is never hashed after a load: the editor drops '\r'.
inline std::string VersionToApprove(const EditorScriptVersion& editor, const std::string& heldBackVersion) {
    switch (editor.Source) {
    case EditorScriptVersion::Kind::LoadedFile:
        return editor.Sha256;
    case EditorScriptVersion::Kind::SavedText:
        return FingerprintLuaScript(editor.SavedBytes);
    case EditorScriptVersion::Kind::NotOpen:
        break;
    }
    return heldBackVersion;
}

// True iff `path` is approved with exactly `sha256`. A path present with a
// DIFFERENT hash is NOT approved (content changed → must be re-approved).
inline bool IsLuaScriptApproved(const std::vector<LuaScriptApproval>& approvals, const std::string& path,
                                const std::string& sha256) {
    for (const LuaScriptApproval& a : approvals) {
        if (a.Path == path) {
            return a.Sha256 == sha256;
        }
    }
    return false;
}

// File name of a path (text after the last '/' or '\\'), lowercased ASCII so Windows
// path case does not split one script into two. Pure.
inline std::string LuaScriptBasenameKey(const std::string& path) {
    const std::string::size_type slash = path.find_last_of("/\\");
    std::string name = (slash == std::string::npos) ? path : path.substr(slash + 1);
    for (char& c : name) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return name;
}

// True iff an approval carries exactly `sha256` for a script of the same file name as
// `path`, in any folder. The same bytes the user already approved are trusted when the
// Scripts/ folder moves (a new build tree, worktree, or install location). Binding to
// the file name keeps the approval tied to the script's role: approved RunLua.lua bytes
// copied over SmatchetHooks.lua do not become an approved startup hook. New or changed
// content still matches nothing.
inline bool IsLuaScriptContentApproved(const std::vector<LuaScriptApproval>& approvals, const std::string& path,
                                       const std::string& sha256) {
    if (sha256.empty()) {
        return false;
    }
    const std::string name = LuaScriptBasenameKey(path);
    for (const LuaScriptApproval& a : approvals) {
        if (a.Sha256 == sha256 && LuaScriptBasenameKey(a.Path) == name) {
            return true;
        }
    }
    return false;
}

enum class LuaConsentVerdict {
    Approved, // execution may proceed
    Blocked   // execution must be refused (fail closed)
};

// The gate decision. When enforcement is off (operator kill-switch) everything is
// Approved. Otherwise a script is Approved only if its current content matches a
// stored approval — at this path, or (same bytes, same file name) in any other folder. Pure — the caller performs the
// read/hash and reacts to the verdict (refuse + log in non-interactive contexts; refuse + surface an approval
// affordance in interactive ones).
inline LuaConsentVerdict DecideLuaConsent(bool enforced, const std::vector<LuaScriptApproval>& approvals,
                                          const std::string& path, const std::string& sha256) {
    if (!enforced) {
        return LuaConsentVerdict::Approved;
    }
    return (IsLuaScriptApproved(approvals, path, sha256) || IsLuaScriptContentApproved(approvals, path, sha256))
               ? LuaConsentVerdict::Approved
               : LuaConsentVerdict::Blocked;
}

// The text luaL_loadfilex would compile for a file holding `scriptBytes`: a leading UTF-8 BOM
// is dropped, and a first line starting with '#' (a shebang) is dropped but its newline kept, so
// line numbers in error messages match the file. load_buffer has no such handling, so a script run
// from bytes already read goes through this first. The fingerprint is always taken over the
// original bytes, never this text. Pure.
inline std::string LuaChunkTextForLoad(const std::string& scriptBytes) {
    std::string::size_type start = 0;
    if (scriptBytes.size() >= 3 && static_cast<unsigned char>(scriptBytes[0]) == 0xEF &&
        static_cast<unsigned char>(scriptBytes[1]) == 0xBB && static_cast<unsigned char>(scriptBytes[2]) == 0xBF) {
        start = 3;
    }
    if (start < scriptBytes.size() && scriptBytes[start] == '#') {
        const std::string::size_type nl = scriptBytes.find('\n', start);
        return (nl == std::string::npos) ? std::string() : scriptBytes.substr(nl);
    }
    return scriptBytes.substr(start);
}

// Insert/replace the approval for `path` with `sha256`, returning the updated
// list. A prior entry for the same path (e.g. an earlier content version) is
// replaced, so the list holds at most one fingerprint per path. Pure — the caller
// persists the result to config.
inline std::vector<LuaScriptApproval> WithApproval(std::vector<LuaScriptApproval> approvals, const std::string& path,
                                                   const std::string& sha256) {
    for (LuaScriptApproval& a : approvals) {
        if (a.Path == path) {
            a.Sha256 = sha256;
            return approvals;
        }
    }
    LuaScriptApproval added;
    added.Path = path;
    added.Sha256 = sha256;
    approvals.push_back(added);
    return approvals;
}

// Remove any approval for `path`, returning the updated list. Because approval is
// trusted by content, every entry carrying a revoked fingerprint is dropped too: the
// fingerprint stored for `path`, and `currentSha256` (the bytes now at `path`, when the
// caller could read them). Otherwise the same bytes would stay approved through an entry
// recorded at another folder and the revoke would not take effect. Pure.
inline std::vector<LuaScriptApproval> WithoutApproval(std::vector<LuaScriptApproval> approvals, const std::string& path,
                                                      const std::string& currentSha256 = std::string()) {
    std::vector<std::string> revokedShas;
    if (!currentSha256.empty()) {
        revokedShas.push_back(currentSha256);
    }
    for (const LuaScriptApproval& a : approvals) {
        if (a.Path == path && !a.Sha256.empty()) {
            revokedShas.push_back(a.Sha256);
        }
    }
    std::vector<LuaScriptApproval> out;
    out.reserve(approvals.size());
    for (LuaScriptApproval& a : approvals) {
        if (a.Path == path) {
            continue;
        }
        bool sharesRevokedContent = false;
        for (const std::string& sha : revokedShas) {
            if (a.Sha256 == sha) {
                sharesRevokedContent = true;
                break;
            }
        }
        if (!sharesRevokedContent) {
            out.push_back(a);
        }
    }
    return out;
}

// Every approval whose script has the same file name as `path`, at any folder, removed. Part of
// every revoke: an approval stored under an old install folder for an older version (or for a script
// that cannot be read now) is missed by WithoutApproval, and content matching
// (IsLuaScriptContentApproved) is bound to the file name, not the folder. Dropping them all is the
// only way the revoke still holds when those bytes come back at the new path. Pure.
inline std::vector<LuaScriptApproval> WithoutApprovalsForBasename(std::vector<LuaScriptApproval> approvals,
                                                                  const std::string& path) {
    const std::string key = LuaScriptBasenameKey(path);
    approvals.erase(std::remove_if(approvals.begin(), approvals.end(),
                                   [&key](const LuaScriptApproval& a) { return LuaScriptBasenameKey(a.Path) == key; }),
                    approvals.end());
    return approvals;
}

// Decides whether a run queued after an approve may still go ahead, given revokes that may have
// overlapped it. The approve takes Snapshot() before it writes; the queued run calls
// MayRunApprovedFrom(snapshot). A revoke wraps its config write in a Scope, which marks a revoke in
// flight and bumps the generation on entry and on exit. The run proceeds only when no revoke is in
// flight and the generation has not moved, so a revoke that started before the run (even one whose
// write already removed the approval but has not returned) always wins. A snapshot taken after a
// revoke returned belongs to an approve that came after it, which stands. Lock-free.
class RevokeGate {
  public:
    std::uint64_t Snapshot() const { return generation_.load(std::memory_order_acquire); }
    bool MayRunApprovedFrom(std::uint64_t snapshot) const {
        // In-flight first: a revoke seen in flight refuses, and one seen finished (in-flight back to
        // zero) has already bumped the generation, so the comparison below refuses. A revoke not yet
        // visible here may still pass: the run is then ordered before that revoke, and the
        // automation worker re-checks consent on every later job.
        if (inFlight_.load(std::memory_order_acquire) != 0) {
            return false;
        }
        return generation_.load(std::memory_order_acquire) == snapshot;
    }

    class Scope {
      public:
        explicit Scope(RevokeGate& gate) : gate_(gate) {
            gate_.inFlight_.fetch_add(1, std::memory_order_acq_rel);
            gate_.generation_.fetch_add(1, std::memory_order_acq_rel);
        }
        ~Scope() {
            gate_.generation_.fetch_add(1, std::memory_order_acq_rel);
            gate_.inFlight_.fetch_sub(1, std::memory_order_acq_rel);
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

      private:
        RevokeGate& gate_;
    };

  private:
    std::atomic<std::uint64_t> generation_{0};
    std::atomic<std::uint32_t> inFlight_{0};
};

} // namespace lua_consent
} // namespace smatchet
