#pragma once

// LuaScriptLibraryService — the sol-free Lua script library: scripts-directory resolution, *.lua listing,
// the Automation.lua editor read/write, and the first-run script consent gate (approve / revoke / seed /
// check). Moved out of AppController behind ILuaScriptLibraryDeps; AppController keeps its public methods
// as one-line delegators.
// Lifetime: owned by AppController::Impl and built in the AppController constructor — NOT in
// WireCoreServices — because plugin OnEarlyInit resolves and lists scripts before Initialize (#2144).
// Never reset. Its only state besides the deps reference is the held-back and editor-loaded fingerprints, guarded
// by their own leaf mutex; config reads and writes are serialised by ConfigManager.
// Threading: see ILuaScriptLibraryDeps.h.

#include "LuaScriptConsent.h"
#include "SmatchetResult.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

class ILuaScriptLibraryDeps;

class LuaScriptLibraryService {
  public:
    explicit LuaScriptLibraryService(ILuaScriptLibraryDeps& deps);

    LuaScriptLibraryService(const LuaScriptLibraryService&) = delete;
    LuaScriptLibraryService& operator=(const LuaScriptLibraryService&) = delete;

    /// The scripts root every resolution goes through: the latched directory, else the runtime asset
    /// directory's Scripts/ (#2144). Empty, never cwd-relative, when neither is configured.
    std::string LuaScriptsRootDirectory() const;
    /// Root + `filename`; empty (and logged) for a suspicious name or an unconfigured root.
    std::string ResolveLuaScriptPath(const std::string& filename) const;
    bool HasLuaScriptsDirectory() const;
    /// Sorted, de-duplicated *.lua file names (case-insensitive extension) directly under the root.
    std::vector<std::string> ListLuaScriptFiles() const;

    /// Automation.lua contents (8 MiB cap, CR stripped); empty on any failure.
    std::string GetAutomationScriptContent();
    /// Atomic temp-then-rename write of Automation.lua.
    bool SaveAutomationScriptContent(const std::string& content, std::string& outError);

    /// True when the consent gate is off or the script's current bytes are approved. On a block,
    /// `outReason` says why and, when `interactive`, the Scripting window is requested.
    /// Answers a question about the file only: to run the script use ReadConsentedLuaScript, because the
    /// file may change between this call and a second read.
    bool IsLuaScriptConsented(const std::string& resolvedPath, bool interactive, std::string& outReason);
    /// Reads the script once and hands back its bytes when they may run (non-interactive). On false
    /// `outReason` says why and `outBytes` is empty. The caller runs these bytes and never reopens the file.
    bool ReadConsentedLuaScript(const std::string& resolvedPath, std::string& outBytes, std::string& outReason);
    /// The same decision for bytes the caller already read from `resolvedPath`: no file I/O, so the
    /// bytes checked are exactly the bytes that run, and a check on the UI thread does not touch disk.
    bool IsLuaScriptBytesConsented(const std::string& resolvedPath, const std::string& bytes, bool interactive,
                                   std::string& outReason);
    /// The approve command: approves the script's bytes on disk now. Every approve refuses a script with a NUL byte.
    VoidResult ApproveLuaScript(const std::string& scriptName);
    /// The Approve and run button: approves only the version the user could review when they clicked, and
    /// hands back the resolved path and the exact bytes it fingerprinted and approved, so a caller can run
    /// them without reading the file again.
    /// Script open in the Scripting editor (`editor`): only the version the editor loaded or saved. Any
    /// other bytes on disk are refused on every click until the editor reloads them, and the refusal
    /// drops the held-back version. When the editor shows it under another spelling, the click is
    /// refused unless the file system says both are one file.
    /// Script not open there: only `heldBackVersion`, the version held back at the click (HeldBackVersion).
    /// A script that changed since, or one with nothing held back in this process, is refused and its current bytes
    /// are held back instead; if the editor showed another version of it before, they stay refused until it shows them.
    /// Also refuses (and stores nothing) when a revoke overlapped or followed `revokeSnapshot` (see
    /// RevokeSnapshot), so an approve that started before a revoke cannot put the revoked approval back.
    /// Reads and hashes the file: call it off the UI thread.
    VoidResult ApproveLuaScriptReturningBytes(const std::string& scriptName,
                                              const smatchet::lua_consent::EditorScriptVersion& editor,
                                              const std::string& heldBackVersion, std::uint64_t revokeSnapshot,
                                              std::string& outResolvedPath, std::string& outBytes);
    /// Fingerprint of the version of `scriptName` held back now; empty when none is, or when it is not the version the
    /// Scripting editor last showed (NoteVersionInEditor). Taken at the click,
    /// so a reload that holds a newer version back before the worker runs cannot change what the click
    /// approves. Thread-safe, no file I/O.
    std::string HeldBackVersion(const std::string& scriptName) const;
    /// Whether `sha256` is the version of `scriptName` held back now, whatever the editor showed. Thread-safe, no file
    /// I/O.
    bool IsHeldBack(const std::string& scriptName, const std::string& sha256) const;
    /// The Scripting editor showed the version of `scriptName` with fingerprint `sha256`, as loaded from disk. Call it
    /// when the text is visible, not when it is loaded. From then on a click made after the user moved to another
    /// script approves only that version, whatever a reload or a refused click holds back later. Empty: it showed text
    /// that is no loaded version (no file, or edited or saved since the load); that keeps the version recorded before,
    /// and with none recorded no held-back version is approved. Names match without case, as in the editor.
    /// Where two such names are two files, opening one can block the other until it is opened again; the version last
    /// shown decides. Thread-safe, no file I/O.
    void NoteVersionInEditor(const std::string& scriptName, const std::string& sha256);
    /// The setup gate: IsLuaScriptBytesConsented (non-interactive), and on a refusal records `bytes` as
    /// the version held back for the user to review, replacing any earlier one. Approve and run
    /// approves only that version while the script is not open in the Scripting editor. Thread-safe.
    bool CheckSetupScriptConsent(const std::string& resolvedPath, const std::string& bytes, std::string& outReason);
    VoidResult RevokeLuaScript(const std::string& scriptName);
    std::vector<std::string> ListApprovedLuaScriptPaths() const;
    /// One-time trust-on-adoption seed of the scripts present when the gate is first introduced.
    void SeedLuaScriptConsentIfNeeded();

    /// Byte-capped (8 MiB) binary read of a resolved script path; false on open failure or over the cap.
    static bool ReadScriptBytesCapped(const std::string& resolvedPath, std::string& outBytes);

    /// IsLuaScriptConsented's outReason when the script exists but cannot be read (or is over the
    /// cap): a real error, unlike "not approved", which is a decision waiting for the user.
    static const char* const kConsentUnreadableReason;

    /// Revoke/approve-and-run coordination (see smatchet::lua_consent::RevokeGate). An approve takes
    /// RevokeSnapshot() before approving; the queued run asks MayRunApprovedFrom(snapshot), which is
    /// false while any revoke is in flight or once one has happened since. Lock-free, no I/O.
    std::uint64_t RevokeSnapshot() const { return revokeGate_.Snapshot(); }
    bool MayRunApprovedFrom(std::uint64_t snapshot) const { return revokeGate_.MayRunApprovedFrom(snapshot); }

  private:
    /// `onlyVersion`: the one fingerprint to approve; null approves whatever is on disk.
    /// `fromEditor`: that version came from the Scripting editor, so a refusal drops the held-back version.
    VoidResult ApproveLuaScriptImpl(const std::string& scriptName, const std::string* onlyVersion, bool fromEditor,
                                    std::uint64_t revokeSnapshot, std::string& outResolvedPath, std::string& outBytes);

    ILuaScriptLibraryDeps& deps_;
    smatchet::lua_consent::RevokeGate revokeGate_;
    mutable std::mutex heldBackMutex_;                // leaf: guards heldBack_ and editorLoaded_ only
    std::map<std::string, std::string> heldBack_;     // resolved path -> fingerprint of the version held back
    std::map<std::string, std::string> editorLoaded_; // LuaScriptBasenameKey -> fingerprint the editor last showed
};
