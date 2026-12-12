#pragma once

// LuaScriptLibraryService — the sol-free Lua script library: scripts-directory resolution, *.lua listing,
// the Automation.lua editor read/write, and the first-run script consent gate (approve / revoke / seed /
// check). Moved out of AppController behind ILuaScriptLibraryDeps; AppController keeps its public methods
// as one-line delegators.
// Lifetime: owned by AppController::Impl and built in the AppController constructor — NOT in
// WireCoreServices — because plugin OnEarlyInit resolves and lists scripts before Initialize (#2144).
// Never reset. Stateless apart from the deps reference, so it needs no lock of its own; config reads and
// writes are serialised by ConfigManager.
// Threading: see ILuaScriptLibraryDeps.h.

#include "SmatchetResult.h"

#include <atomic>
#include <cstdint>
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
    bool IsLuaScriptConsented(const std::string& resolvedPath, bool interactive, std::string& outReason);
    /// The same decision for bytes the caller already read from `resolvedPath`: no file I/O, so the
    /// bytes checked are exactly the bytes that run, and a check on the UI thread does not touch disk.
    bool IsLuaScriptBytesConsented(const std::string& resolvedPath, const std::string& bytes, bool interactive,
                                   std::string& outReason);
    VoidResult ApproveLuaScript(const std::string& scriptName);
    /// ApproveLuaScript that also hands back the resolved path and the exact bytes it fingerprinted
    /// and approved, so a caller can run those bytes without reading the file again.
    VoidResult ApproveLuaScriptReturningBytes(const std::string& scriptName, std::string& outResolvedPath,
                                              std::string& outBytes);
    VoidResult RevokeLuaScript(const std::string& scriptName);
    std::vector<std::string> ListApprovedLuaScriptPaths() const;
    /// One-time trust-on-adoption seed of the scripts present when the gate is first introduced.
    void SeedLuaScriptConsentIfNeeded();

    /// Byte-capped (8 MiB) binary read of a resolved script path; false on open failure or over the cap.
    static bool ReadScriptBytesCapped(const std::string& resolvedPath, std::string& outBytes);

    /// IsLuaScriptConsented's outReason when the script exists but cannot be read (or is over the
    /// cap): a real error, unlike "not approved", which is a decision waiting for the user.
    static const char* const kConsentUnreadableReason;

    /// Bumped by every successful RevokeLuaScript. A run queued after an approval compares the value
    /// it read before approving with the current one, so a revoke in between wins without a config
    /// read on the UI thread. Lock-free.
    std::uint64_t RevokeGeneration() const { return revokeGeneration_.load(std::memory_order_acquire); }

  private:
    ILuaScriptLibraryDeps& deps_;
    std::atomic<std::uint64_t> revokeGeneration_{0};
};
