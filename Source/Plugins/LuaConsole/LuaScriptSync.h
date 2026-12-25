#pragma once

// The file half of a Save or a Run in the Scripting window: read the script, decide, write. Free of ImGui and of the
// app: a worker that runs it borrows nothing, and tests drive it on real files.

#include "ConfigManager.h"
#include "LuaConsolePlugin_detail.h"
#include "LuaScriptConsent.h"

#include <ghc/filesystem.hpp>

#include <fstream>
#include <ios>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace lua_console_detail {

/// Reads a script for the editor, up to the 8 MiB the app also allows for a run. Worker only: one open or read can take
/// any time on a network share or behind a virus scanner.
inline LuaScriptReadStatus ReadScriptFile(const std::string& path, std::string& out) {
    constexpr std::streamoff kMaxLuaScriptBytes = 8ll * 1024 * 1024;
    ghc::filesystem::ifstream f(ghc::filesystem::u8path(path), std::ios::binary);
    if (!f) {
        // Missing only when the disk says so. A share that is away or a file someone else holds is there but
        // unreadable, and must never look like a new, empty script.
        std::error_code ec;
        const bool exists = ghc::filesystem::exists(ghc::filesystem::u8path(path), ec);
        return ec || exists ? LuaScriptReadStatus::ReadFailed : LuaScriptReadStatus::NotFound;
    }
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    if (size < 0) {
        return LuaScriptReadStatus::ReadFailed;
    }
    if (size > kMaxLuaScriptBytes) {
        return LuaScriptReadStatus::TooLarge;
    }
    f.seekg(0, std::ios::beg);
    out.assign(static_cast<std::size_t>(size), '\0');
    if (size > 0 && !f.read(&out[0], size)) {
        return LuaScriptReadStatus::ReadFailed; // read short: a real file, never a new one
    }
    return LuaScriptReadStatus::Ok;
}

/// Writes through a temporary file and a rename, so a full disk or a crash leaves the old script in place. A linked
/// script stays a link, and the file keeps its access rights.
inline bool WriteScriptFile(const std::string& path, const std::string& body) {
    namespace fs = ghc::filesystem;
    std::error_code ec;
    const fs::path real = fs::canonical(fs::u8path(path), ec);
    if (ec) {
        std::error_code linkEc;
        if (fs::is_symlink(fs::u8path(path), linkEc)) {
            return false; // a link to nowhere: the rename would put a file in its place
        }
    }
    const std::string target = ec ? path : real.u8string();
#if !defined(_WIN32)
    const fs::perms rights = fs::status(fs::u8path(target), ec).permissions();
    const bool hadFile = !ec && rights != fs::perms::unknown && rights != fs::perms::none;
    if (hadFile && (rights & fs::perms::owner_write) == fs::perms::none) {
        return false; // read-only on purpose, and a rename would not care
    }
#endif
    if (!ConfigManager::AtomicWriteTextFile(target, body)) {
        return false;
    }
#if !defined(_WIN32)
    if (hadFile) {
        fs::permissions(fs::u8path(target), rights, ec); // best effort: the text itself is saved
    }
#endif
    return true;
}

/// Compares the file with the editor and writes the editor text when it wins. Worker only.
inline ScriptSyncResult SyncScriptFile(const ScriptSyncRequest& request) {
    ScriptSyncResult result;
    std::string bytes;
    const LuaScriptReadStatus status = ReadScriptFile(request.Path, bytes);
    const std::string body = EditorTextAsFile(request.EditorText);

    ScriptDiskView disk;
    disk.Missing = status == LuaScriptReadStatus::NotFound;
    disk.Unreadable = status == LuaScriptReadStatus::ReadFailed || status == LuaScriptReadStatus::TooLarge;
    if (status == LuaScriptReadStatus::Ok) {
        result.DiskFingerprint = smatchet::lua_consent::FingerprintLuaScript(bytes);
        result.DiskText = FileTextAsEditorText(bytes);
        disk.IsLoadedVersion = result.DiskFingerprint == request.LoadedFingerprint;
        disk.IsConfirmedVersion = result.DiskFingerprint == request.OverwriteFingerprint;
        disk.IsEditorText = result.DiskText == body;
    }
    result.Step = DecideScriptSync(disk, request.EditorHasEdits);
    if (result.Step == ScriptSyncStep::Refuse) {
        result.Error = status == LuaScriptReadStatus::TooLarge
                           ? "The file on disk is now too large to edit here: " + request.Name
                           : "Could not read the script on disk, so it was not touched: " + request.Name;
    } else if (result.Step == ScriptSyncStep::Write) {
        if (WriteScriptFile(request.Path, body)) {
            result.DiskFingerprint = smatchet::lua_consent::FingerprintLuaScript(body);
            bytes = body;
        } else {
            result.Step = ScriptSyncStep::Refuse;
            result.Error = "Could not write the script (disk full or no write access): " + request.Name;
        }
    }
    if (request.Then == ScriptFollowUp::RunHooks) {
        result.FileBytes = std::move(bytes); // the run needs no second read on the UI thread
    }
    return result;
}

} // namespace lua_console_detail
