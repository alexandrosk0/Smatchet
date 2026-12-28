// LuaScriptLibraryService.cpp — the sol-free Lua script-file + first-run consent cluster, moved out of
// AppController (plan docs/plans/active/refactor-quickwins-parser-lua-service.md § Commit 4). The bodies
// are the former AppController_LuaScriptFiles.cpp definitions; the only edits are the class qualifier and
// the two AppController members they touched, now reached through ILuaScriptLibraryDeps. Compiled
// unconditionally (not Lua-gated): script-path resolution and Scripts/ enumeration work in the no-Lua
// build too.
#include "LuaScriptLibraryService.h"

#include "ILuaScriptLibraryDeps.h"
#include "ConfigManager.h"      // ConfigManager::AtomicWriteTextFile — hardened temp-then-rename writer
#include "EnvUtil.h"            // smatchet::env::ReadVar — portable getenv (SMATCHET_LUA_CONSENT kill-switch)
#include "LuaScriptConsent.h"   // consent decision core (path + sha-256 fingerprints)
#include "LuaScriptsRootPure.h" // scripts-root derivation shared with the pre-Initialize path (#2144)
#include "Logger.h"

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {
// Byte-capped binary read of a resolved Lua script path. Returns false on open failure or when
// the file exceeds the cap (SECURITY_AUDIT #33 class — no unbounded slurp). The same cap the
// automation-script editor uses; scripts are small.
bool ReadLuaScriptBytesCapped(const std::string& resolvedPath, std::string& outBytes) {
    constexpr std::streamoff kMaxLuaScriptBytes = 8ll * 1024 * 1024;
    std::ifstream ifs(resolvedPath, std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }
    ifs.seekg(0, std::ios::end);
    const std::streamoff size = ifs.tellg();
    if (size < 0 || size > kMaxLuaScriptBytes) {
        return false;
    }
    ifs.seekg(0, std::ios::beg);
    outBytes.assign(static_cast<std::size_t>(size), '\0');
    if (size > 0 && !ifs.read(&outBytes[0], size)) {
        return false;
    }
    return true;
}

// SMATCHET_LUA_CONSENT=off|0|false|no forces the gate off for this process (operator escape
// hatch, e.g. if a fingerprint mismatch is wrongly blocking a legit workflow).
bool ConsentDisabledByEnv() {
    std::string v = smatchet::env::ReadVar("SMATCHET_LUA_CONSENT");
    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return v == "off" || v == "0" || v == "false" || v == "no";
}
} // namespace

LuaScriptLibraryService::LuaScriptLibraryService(ILuaScriptLibraryDeps& deps) : deps_(deps) {}

std::string LuaScriptLibraryService::LuaScriptsRootDirectory() const {

    // The latched member wins once Initialize has assigned it; before that (plugin OnEarlyInit,
    // #2144) the same root is derived from the runtime asset directory the host published during
    // bootstrap. Still empty — never cwd-relative — when no asset directory is configured.
    return smatchet::lua_scripts::ResolveScriptsRoot(deps_.LatchedLuaScriptsDirectory(),
                                                     ConfigManager::GetRuntimeAssetDirectory());
}

std::string LuaScriptLibraryService::ResolveLuaScriptPath(const std::string& filename) const {

    if (filename.empty() || filename.find("..") != std::string::npos || filename.find(':') != std::string::npos ||

        (!filename.empty() && (filename[0] == '/' || filename[0] == '\\'))) {

        LOG_WARN("ResolveLuaScriptPath: blocked suspicious script path=%s", filename.c_str());

        return std::string();
    }

    const std::string root = LuaScriptsRootDirectory();

    if (!root.empty()) {

        return root + filename;
    }

    // Fail closed when the configured scripts root is unset (GetRuntimeAssetDirectory empty).
    // The old cwd-relative "Scripts/" fallback meant launching Smatchet from an untrusted
    // working directory surfaced — and resolved for execution — whatever .lua files that
    // directory happened to carry.
    LOG_WARN("ResolveLuaScriptPath: scripts directory is not configured; refusing cwd-relative "
             "resolution of %s",
             filename.c_str());

    return std::string();
}

bool LuaScriptLibraryService::HasLuaScriptsDirectory() const { return !LuaScriptsRootDirectory().empty(); }

std::vector<std::string> LuaScriptLibraryService::ListLuaScriptFiles() const {

    namespace fs = ghc::filesystem;

    std::vector<std::string> out;

    try {

        std::error_code ec;

        const std::string rootDir = LuaScriptsRootDirectory();

        if (rootDir.empty()) {

            // Match ResolveLuaScriptPath: no configured scripts root -> no cwd-relative
            // enumeration (an untrusted working directory's .lua files must not appear in
            // the script picker).
            return out;
        }

        const fs::path root(rootDir);

        if (!fs::is_directory(root, ec)) {

            return out;
        }

        fs::directory_iterator it(root, ec);
        if (ec) {
            LOG_WARN("ListLuaScriptFiles: failed to enumerate %s: %s", root.string().c_str(), ec.message().c_str());
            return out;
        }
        const fs::directory_iterator end;
        for (; it != end; it.increment(ec)) {

            if (ec) {

                break;
            }

            const auto& ent = *it;
            if (!ent.is_regular_file(ec)) {

                continue;
            }

            const std::string fname = ent.path().filename().string();

            if (fname.size() < 5) {

                continue;
            }

            std::string ext = fname.substr(fname.size() - 4);

            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

            if (ext != ".lua") {

                continue;
            }

            out.push_back(fname);
        }

        std::sort(out.begin(), out.end());

        out.erase(std::unique(out.begin(), out.end()), out.end());

    } catch (const std::exception& ex) {

        LOG_WARN("ListLuaScriptFiles: exception (returning partial/empty): %s", ex.what());

        out.clear();

    } catch (...) {

        LOG_WARN("ListLuaScriptFiles: unknown exception (returning empty).");

        out.clear();
    }

    return out;
}

std::string LuaScriptLibraryService::GetAutomationScriptContent() {

    std::string path = ResolveLuaScriptPath("Automation.lua");

    if (path.empty())
        return "";

    std::ifstream ifs(path, std::ios::binary);

    if (!ifs.is_open())
        return "";

    // Byte-capped read (SECURITY_AUDIT #33 class): an oversized Automation.lua must not be
    // slurped fully into memory before any validation. 8 MiB dwarfs any real automation script.
    constexpr std::streamoff kMaxAutomationScriptBytes = 8ll * 1024 * 1024;
    ifs.seekg(0, std::ios::end);
    const std::streamoff size = ifs.tellg();
    if (size < 0 || size > kMaxAutomationScriptBytes) {
        LOG_WARN("GetAutomationScriptContent: refusing %s (size=%lld bytes, cap=%lld).", path.c_str(),
                 static_cast<long long>(size), static_cast<long long>(kMaxAutomationScriptBytes));
        return "";
    }
    ifs.seekg(0, std::ios::beg);

    std::string content(static_cast<std::size_t>(size), '\0');
    if (size > 0 && !ifs.read(&content[0], size)) {
        LOG_WARN("GetAutomationScriptContent: short read on %s.", path.c_str());
        return "";
    }

    // The pre-cap implementation opened in text mode (CRLF -> LF on Windows); the binary open
    // above makes the size cap exact, so normalize line endings here to keep the editor/Lua
    // round-trip identical.
    content.erase(std::remove(content.begin(), content.end(), '\r'), content.end());

    return content;
}

bool LuaScriptLibraryService::SaveAutomationScriptContent(const std::string& content, std::string& outError) {

    std::string path = ResolveLuaScriptPath("Automation.lua");

    if (path.empty()) {

        outError = "Invalid path";

        return false;
    }

    // Atomic write via temp-then-rename so an I/O error mid-write cannot destroy the existing
    // Automation.lua. The previous std::ofstream(trunc) truncated the file up front, wrote with no
    // flush, and returned true without a stream-state check — a disk-full/quota/device error after
    // open silently lost the script while the caller was told the save succeeded (#1742). Reuses
    // ConfigManager's hardened writer (POSIX O_NOFOLLOW fd / Windows MoveFileEx, parent-dir fsync).
    if (!ConfigManager::AtomicWriteTextFile(path, content)) {

        outError = "Could not write file: " + path;

        return false;
    }

    return true;
}

// --- First-run Lua script consent gate ------------------------------------------------------

bool LuaScriptLibraryService::IsLuaScriptConsented(const std::string& resolvedPath, bool interactive,
                                                   std::string& outReason) {
    outReason.clear();
    if (resolvedPath.empty()) {
        outReason = "invalid script path";
        return false;
    }

    const TrackerConfig cfg = ConfigManager::Load();
    const bool enforced = cfg.LuaScriptConsentEnforced && !ConsentDisabledByEnv();
    if (!enforced) {
        return true;
    }

    std::string bytes;
    if (!ReadLuaScriptBytesCapped(resolvedPath, bytes)) {
        // Fail closed: a script we cannot read/hash cannot be proven approved.
        outReason = kConsentUnreadableReason;
        if (interactive) {
            deps_.RequestScriptingWindowOpen();
        }
        return false;
    }

    return IsLuaScriptBytesConsented(resolvedPath, bytes, interactive, outReason);
}

bool LuaScriptLibraryService::IsLuaScriptBytesConsented(const std::string& resolvedPath, const std::string& bytes,
                                                        bool interactive, std::string& outReason) {
    outReason.clear();
    if (resolvedPath.empty()) {
        outReason = "invalid script path";
        return false;
    }
    const TrackerConfig cfg = ConfigManager::Load();
    if (!cfg.LuaScriptConsentEnforced || ConsentDisabledByEnv()) {
        return true;
    }
    const std::string sha = smatchet::lua_consent::FingerprintLuaScript(bytes);
    if (smatchet::lua_consent::DecideLuaConsent(true, cfg.ApprovedLuaScripts, resolvedPath, sha) ==
        smatchet::lua_consent::LuaConsentVerdict::Approved) {
        return true;
    }

    outReason = "Lua script is not approved — review it, then approve it before it can run "
                "(lua.approve-script in the command palette). Path: " +
                resolvedPath;
    LOG_WARN("Lua consent: blocked unapproved script path=%s", resolvedPath.c_str());
    if (interactive) {
        deps_.RequestScriptingWindowOpen();
    }
    return false;
}

bool LuaScriptLibraryService::ReadConsentedLuaScript(const std::string& resolvedPath, std::string& outBytes,
                                                     std::string& outReason) {
    outReason.clear();
    if (!ReadLuaScriptBytesCapped(resolvedPath, outBytes)) {
        outBytes.clear();
        outReason = kConsentUnreadableReason;
        return false;
    }
    if (!IsLuaScriptBytesConsented(resolvedPath, outBytes, /*interactive=*/false, outReason)) {
        outBytes.clear();
        return false;
    }
    return true;
}

const char* const LuaScriptLibraryService::kConsentUnreadableReason =
    "script could not be read for consent verification (missing, unreadable or larger than 8 MiB)";

bool LuaScriptLibraryService::ReadScriptBytesCapped(const std::string& resolvedPath, std::string& outBytes) {
    return ReadLuaScriptBytesCapped(resolvedPath, outBytes);
}

VoidResult LuaScriptLibraryService::ApproveLuaScript(const std::string& scriptName) {
    std::string resolved;
    std::string bytes;
    return ApproveLuaScriptImpl(scriptName, /*onlyVersion=*/nullptr, /*fromEditor=*/false, RevokeSnapshot(), resolved,
                                bytes);
}

VoidResult LuaScriptLibraryService::ApproveLuaScriptReturningBytes(
    const std::string& scriptName, const smatchet::lua_consent::EditorScriptVersion& editor,
    const std::string& heldBackVersion, std::uint64_t revokeSnapshot, std::string& outResolvedPath,
    std::string& outBytes) {
    const std::string onlyVersion = smatchet::lua_consent::VersionToApprove(editor, heldBackVersion);
    const bool fromEditor = editor.Source != smatchet::lua_consent::EditorScriptVersion::Kind::NotOpen;
    if (fromEditor && editor.ScriptName != scriptName) {
        // Two spellings: one file or two, depending on the volume. Only a yes counts. equivalent() also compares size
        // and time, so a file written meanwhile can look like two: a no never means "not open in the editor".
        namespace fs = ghc::filesystem;
        const std::string shown = ResolveLuaScriptPath(editor.ScriptName);
        const std::string clicked = ResolveLuaScriptPath(scriptName);
        std::error_code ec;
        if (shown.empty() || clicked.empty() || !fs::equivalent(fs::u8path(shown), fs::u8path(clicked), ec)) {
            {
                std::lock_guard<std::mutex> lock(heldBackMutex_);
                heldBack_.erase(clicked); // like every refusal of the editor's version (see ApproveLuaScriptImpl)
            }
            LOG_INFO("Lua consent: the editor shows %s, not %s; not approved", shown.c_str(), clicked.c_str());
            return VoidResult::Err("the Scripting editor shows " + editor.ScriptName +
                                   ", which may be another file. Pick " + scriptName +
                                   " there to review it, then approve again");
        }
    }
    return ApproveLuaScriptImpl(scriptName, &onlyVersion, fromEditor, revokeSnapshot, outResolvedPath, outBytes);
}

std::string LuaScriptLibraryService::HeldBackVersion(const std::string& scriptName) const {
    const std::string resolved = ResolveLuaScriptPath(scriptName);
    std::lock_guard<std::mutex> lock(heldBackMutex_);
    const auto it = heldBack_.find(resolved);
    if (it == heldBack_.end()) {
        return std::string();
    }
    const auto loaded = editorLoaded_.find(smatchet::lua_consent::LuaScriptBasenameKey(scriptName));
    return loaded == editorLoaded_.end() || loaded->second == it->second ? it->second : std::string();
}

bool LuaScriptLibraryService::IsHeldBack(const std::string& scriptName, const std::string& sha256) const {
    const std::string resolved = ResolveLuaScriptPath(scriptName);
    std::lock_guard<std::mutex> lock(heldBackMutex_);
    const auto it = heldBack_.find(resolved);
    return it != heldBack_.end() && it->second == sha256;
}

void LuaScriptLibraryService::NoteVersionInEditor(const std::string& scriptName, const std::string& sha256) {
    std::lock_guard<std::mutex> lock(heldBackMutex_);
    std::string& shown = editorLoaded_[smatchet::lua_consent::LuaScriptBasenameKey(scriptName)];
    if (!sha256.empty()) {
        shown = sha256;
    }
}

bool LuaScriptLibraryService::CheckSetupScriptConsent(const std::string& resolvedPath, const std::string& bytes,
                                                      std::string& outReason) {
    if (IsLuaScriptBytesConsented(resolvedPath, bytes, /*interactive=*/false, outReason)) {
        return true;
    }
    const std::string sha = smatchet::lua_consent::FingerprintLuaScript(bytes);
    std::lock_guard<std::mutex> lock(heldBackMutex_);
    heldBack_[resolvedPath] = sha;
    return false;
}

VoidResult LuaScriptLibraryService::ApproveLuaScriptImpl(const std::string& scriptName, const std::string* onlyVersion,
                                                         bool fromEditor, std::uint64_t revokeSnapshot,
                                                         std::string& outResolvedPath, std::string& outBytes) {
    const std::string resolved = ResolveLuaScriptPath(scriptName);
    if (resolved.empty()) {
        return VoidResult::Err("Invalid or unresolvable script name: " + scriptName);
    }
    // Refusing a version the editor sent leaves none approvable without the editor: neither the bytes on disk now nor
    // the ones held back before were shown. Clicks the window refuses itself never get here and drop nothing.
    const auto dropHeldBack = [this, &resolved]() {
        std::lock_guard<std::mutex> lock(heldBackMutex_);
        heldBack_.erase(resolved);
    };
    std::string bytes;
    if (!ReadLuaScriptBytesCapped(resolved, bytes)) {
        if (fromEditor) {
            dropHeldBack();
        }
        return VoidResult::Err("Script could not be read: " + resolved);
    }
    const std::string sha = smatchet::lua_consent::FingerprintLuaScript(bytes);
    if (onlyVersion != nullptr && *onlyVersion != sha && fromEditor) {
        // The editor shows other text than the file holds. Keep refusing until it reloads.
        dropHeldBack();
        LOG_INFO("Lua consent: %s is not the version open in the editor; not approved", resolved.c_str());
        return VoidResult::Err(scriptName + " on disk is not the version shown in the Scripting editor; use Reload "
                                            "from disk to review it, then approve again");
    }
    if (onlyVersion != nullptr && *onlyVersion != sha) {
        // The click approved the version held back then. Other bytes on disk now (an edit by another
        // program, or by the user in the Scripting editor) were never shown as the version to approve:
        // refuse, and hold them back instead (HeldBackVersion says when a later click may approve them).
        {
            std::lock_guard<std::mutex> lock(heldBackMutex_);
            heldBack_[resolved] = sha;
        }
        LOG_INFO("Lua consent: %s changed since it was held back; not approved", resolved.c_str());
        return VoidResult::Err(
            scriptName +
            " changed since it was held back or reviewed; open it in the Scripting editor to review it, then approve "
            "again");
    }
    if (bytes.find('\0') != std::string::npos) {
        LOG_INFO("Lua consent: %s contains a NUL byte; not approved", resolved.c_str());
        return VoidResult::Err(scriptName +
                               " contains a NUL byte, so it is not plain Lua source. Use the source text, saved "
                               "as UTF-8 (not a compiled script), and write \\0 inside a string");
    }

    // Update, not Load-modify-Save: the read happens inside the config write lock, so a UI config
    // change landing between the two can no longer be clobbered by this one-field edit (#2191).
    //
    // The revoke check runs inside the same write lock as RevokeLuaScript's own Update. A revoke
    // whose write came first had already bumped the generation (before taking the lock), so this
    // sees it and stores nothing; a revoke whose write comes later removes this approval itself.
    // Either way an approve that began before a revoke cannot outlive it. A fresh approve, which
    // snapshots after the revoke returned, is stored as usual.
    bool revokedMeanwhile = false;
    bool stored = false;
    ConfigManager::Update(
        [this, &resolved, &sha, revokeSnapshot, &revokedMeanwhile](TrackerConfig& cfg) {
            if (!revokeGate_.MayRunApprovedFrom(revokeSnapshot)) {
                revokedMeanwhile = true;
                return;
            }
            cfg.ApprovedLuaScripts = smatchet::lua_consent::WithApproval(cfg.ApprovedLuaScripts, resolved, sha);
            // Approving a specific script also settles the one-time seeding boundary — the user has
            // now made an explicit decision, so don't later auto-trust the whole directory over them.
            cfg.LuaScriptConsentInitialized = true;
        },
        &stored);
    if (revokedMeanwhile) {
        LOG_INFO("Lua consent: approve of %s not stored; a revoke overlapped it", resolved.c_str());
        return VoidResult::Err("a revoke happened while approving; approve again to trust this script");
    }
    // Ask Update itself whether the write landed: a failed approval is dropped, never retried later.
    // The consent check cannot tell: it passes everything while enforcement is off.
    if (!stored) {
        LOG_WARN("Lua consent: approval of %s could not be saved", resolved.c_str());
        return VoidResult::Err("the approval could not be saved to smatchet_config.json; try again");
    }
    LOG_INFO("Lua consent: approved script path=%s sha=%s", resolved.c_str(), sha.c_str());
    outResolvedPath = resolved;
    outBytes = std::move(bytes);
    return VoidOk();
}

VoidResult LuaScriptLibraryService::RevokeLuaScript(const std::string& scriptName) {
    const std::string resolved = ResolveLuaScriptPath(scriptName);
    if (resolved.empty()) {
        return VoidResult::Err("Invalid or unresolvable script name: " + scriptName);
    }
    // Approval is trusted by content, so revoke the bytes now at this path too: after an install
    // moved, the stored approval sits under the OLD folder and a path-only revoke would match nothing.
    // Hashed before the write transaction (no file I/O under the config write lock).
    // Unreadable (moved away, locked) leaves it empty; the file-name step below covers that.
    std::string currentSha;
    {
        std::string bytes;
        if (ReadLuaScriptBytesCapped(resolved, bytes)) {
            currentSha = smatchet::lua_consent::FingerprintLuaScript(bytes);
        }
    }
    bool stored = false;
    {
        // In flight for the whole write, so a run queued after an approve that overlapped this revoke
        // never runs (see RevokeGate). A failed write only costs a skipped run the user can retry.
        const smatchet::lua_consent::RevokeGate::Scope revoking(revokeGate_);
        ConfigManager::Update(
            [&resolved, &currentSha](TrackerConfig& cfg) { // read-inside-the-write-lock (#2191)
                cfg.ApprovedLuaScripts =
                    smatchet::lua_consent::WithoutApproval(cfg.ApprovedLuaScripts, resolved, currentSha);
                // Then every approval with this file name: one stored under an old install folder for
                // an older version matches neither this path nor the bytes here now, yet would let that
                // version run again.
                cfg.ApprovedLuaScripts =
                    smatchet::lua_consent::WithoutApprovalsForBasename(cfg.ApprovedLuaScripts, resolved);
                // An explicit decision, like an approve: a seed still owed (its write failed) must not
                // approve this script again at the next launch.
                cfg.LuaScriptConsentInitialized = true;
            },
            &stored);
    }
    if (!stored) {
        // The approval is still on disk, so the script can still run: never report that as revoked.
        LOG_WARN("Lua consent: revoke of %s could not be saved", resolved.c_str());
        return VoidResult::Err("the revoke could not be saved to smatchet_config.json, so the script may still be "
                               "approved; try again");
    }
    LOG_INFO("Lua consent: revoked every approval with the file name of path=%s", resolved.c_str());
    return VoidOk();
}

std::vector<std::string> LuaScriptLibraryService::ListApprovedLuaScriptPaths() const {
    const TrackerConfig cfg = ConfigManager::Load();
    std::vector<std::string> out;
    out.reserve(cfg.ApprovedLuaScripts.size());
    for (const auto& a : cfg.ApprovedLuaScripts) {
        out.push_back(a.Path);
    }
    return out;
}

void LuaScriptLibraryService::SeedLuaScriptConsentIfNeeded() {
    if (ConfigManager::Load().LuaScriptConsentInitialized) {
        return;
    }

    // Trust-on-adoption: the scripts already present when the gate is first introduced were put
    // there by this user, so seed them as approved to avoid breaking existing setups. Everything
    // that arrives AFTER this boundary must be explicitly approved. This runs exactly once.
    //
    // Hash every script BEFORE opening the config write transaction: the mutation handed to
    // ConfigManager::Update runs with the config write lock held (#2191), so it must stay a plain
    // in-memory fold — reading and SHA-256-ing a directory of scripts under that lock would stall
    // every other config writer in the process.
    std::vector<std::pair<std::string, std::string>> approvals; // resolved path -> sha-256
    const std::vector<std::string> existing = ListLuaScriptFiles();
    approvals.reserve(existing.size());
    for (const std::string& name : existing) {
        const std::string resolved = ResolveLuaScriptPath(name);
        if (resolved.empty()) {
            continue;
        }
        std::string bytes;
        if (!ReadLuaScriptBytesCapped(resolved, bytes)) {
            continue;
        }
        approvals.emplace_back(resolved, smatchet::lua_consent::FingerprintLuaScript(bytes));
    }

    bool stored = false;
    ConfigManager::Update(
        [&approvals](TrackerConfig& cfg) {
            // Re-checked inside the write lock: a concurrent seed (or an explicit approval that
            // settled the boundary) must not be re-seeded over.
            if (cfg.LuaScriptConsentInitialized) {
                return;
            }
            for (const auto& a : approvals) {
                cfg.ApprovedLuaScripts = smatchet::lua_consent::WithApproval(cfg.ApprovedLuaScripts, a.first, a.second);
            }
            cfg.LuaScriptConsentInitialized = true;
        },
        &stored);
    if (!stored) {
        LOG_WARN("Lua consent: the one-time seed could not be saved; existing scripts are not trusted until approved");
        return;
    }
    LOG_INFO("Lua consent: one-time seed — trusted %zu pre-existing script(s); new/changed scripts now require "
             "explicit approval.",
             approvals.size());
}
