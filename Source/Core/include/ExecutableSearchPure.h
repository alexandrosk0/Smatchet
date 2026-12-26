#pragma once

// Where a program named without a folder ("p4", "p4vc") may be started from on Windows. Pure C++14, no platform
// headers, so the rules run on every host (tests/Core/ExecutableSearchPure.test.cpp); the Windows side is
// SubprocessCapture::ResolveTrustedExecutable.
//
// SearchPathW, CreateProcessW and ShellExecuteW all look in the current directory for a bare name. The app may be
// started from a downloaded folder, and a p4.exe lying there must not run (#3157). So the folders are listed
// here, without the current directory, and a PATH entry that depends on it ("", ".", "tools", "\tools", "C:tools")
// is left out as well.

#include "StringUtil.h"

#include <algorithm>
#include <initializer_list>
#include <string>
#include <vector>

namespace smatchet {
namespace executable_search {

inline bool IsSeparator(wchar_t c) { return c == L'\\' || c == L'/'; }

/// True for a path that means the same folder whatever the current directory and drive are: `C:\...` or `\\server\...`.
inline bool IsFullyQualified(const std::wstring& path) {
    if (path.size() >= 3 && path[1] == L':' && IsSeparator(path[2])) {
        const wchar_t drive = path[0];
        return (drive >= L'A' && drive <= L'Z') || (drive >= L'a' && drive <= L'z');
    }
    return path.size() >= 3 && IsSeparator(path[0]) && IsSeparator(path[1]) && !IsSeparator(path[2]);
}

/// True for a name to search for; false for anything with a folder or drive in it, which names one file already.
inline bool IsBareName(const std::wstring& name) {
    return !name.empty() && name.find_first_of(L"\\/:") == std::wstring::npos;
}

/// True for a path with a folder or drive in it that names another file when the current directory or drive changes:
/// `.\p4.exe`, `tools\p4.exe`, `\tools\p4.exe`, `C:p4.exe`.
inline bool DependsOnCurrentDirectory(const std::wstring& path) {
    return !path.empty() && !IsBareName(path) && !IsFullyQualified(path);
}

/// `path` without the one pair of quotes people put around a path with spaces.
inline std::wstring WithoutQuotes(const std::wstring& path) {
    const bool quoted = path.size() >= 2 && path.front() == L'"' && path.back() == L'"';
    return quoted ? path.substr(1, path.size() - 2) : path;
}

/// How to start the program a setting names.
struct ProgramChoice {
    enum class Kind {
        Refused,  // depends on the current directory
        FullPath, // `name` is the file to start
        Search,   // `name` is looked for in the trusted folders
    };
    Kind kind;
    std::wstring name; // without quotes around it
};

inline ProgramChoice ChooseProgram(const std::wstring& setting) {
    const std::wstring name = WithoutQuotes(setting);
    if (IsBareName(name)) {
        return {ProgramChoice::Kind::Search, name};
    }
    return {IsFullyQualified(name) ? ProgramChoice::Kind::FullPath : ProgramChoice::Kind::Refused, name};
}

/// True unless `exe` is a .exe or .com file. Windows starts a batch file through cmd.exe, which gives characters a
/// meaning that argument quoting does not take away; a path without an extension may turn out to be one.
inline bool MayRunThroughCmd(const std::string& exe) {
    const std::string extension = exe.size() < 4 ? std::string() : ToLowerAsciiCopy(exe.substr(exe.size() - 4));
    return extension != ".exe" && extension != ".com";
}

/// `path` without the dots and spaces at its end, which Windows drops when it opens the file: "p4.bat ." is p4.bat.
inline std::string WithoutTrailingDotsAndSpaces(const std::string& path) {
    return path.substr(0, path.find_last_not_of(". ") + 1); // npos + 1 is 0
}

/// True for the name or path of a file that Windows starts through cmd.exe.
inline bool IsBatchFile(const std::string& path) {
    const std::string file = WithoutTrailingDotsAndSpaces(path);
    const std::string extension = file.size() < 4 ? std::string() : ToLowerAsciiCopy(file.substr(file.size() - 4));
    return extension == ".bat" || extension == ".cmd";
}

inline bool HasControlCharacter(const std::string& value) {
    return std::any_of(value.begin(), value.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; });
}

/// True when `value` holds a character cmd.exe acts on: it may start another program (`&`, `|`), redirect a file,
/// expand a variable or end the line. Such a value is never handed to a batch file.
inline bool HasCmdMetaCharacter(const std::string& value) {
    return value.find_first_of("&|<>^%!\"") != std::string::npos || HasControlCharacter(value);
}

/// The path of the batch file `path` as cmd.exe is given it, in quotes on a line made by
/// SubprocessCapturePure::BuildBatchParametersWindows: with backslashes, and without the ending Windows drops. "" when
/// cmd.exe would not read it as nothing but a path. `&`, `^`, `!`, parentheses and spaces are plain text in those
/// quotes; `%` is not, because variables are expanded in quotes too. Device paths (`\\?\`) and a `:` after the drive
/// are not supported there.
inline std::string BatchPathForCmd(const std::string& path) {
    std::string batch = WithoutTrailingDotsAndSpaces(path);
    std::replace(batch.begin(), batch.end(), '/', '\\');
    const bool device = batch.compare(0, 3, "\\\\?") == 0 || batch.compare(0, 3, "\\\\.") == 0;
    const bool stream = batch.size() > 2 && batch.find(':', 2) != std::string::npos;
    return device || stream || batch.find_first_of("%\"") != std::string::npos || HasControlCharacter(batch)
               ? std::string()
               : batch;
}

/// True for an argument a batch file may get without quotes. An allow-list: cmd.exe ends a block at a `)` that a
/// batch file pastes in with %*, and splits %1, %2 ... at `,`, `;`, `=` and some characters beyond ASCII.
template <typename Char> bool IsBareBatchArgument(const std::basic_string<Char>& arg) {
    static const std::string kPlain = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-./\\:@#+";
    const auto isPlain = [](Char c) {
        const char ascii = static_cast<char>(c);
        return static_cast<Char>(ascii) == c && kPlain.find(ascii) != std::string::npos;
    };
    return !arg.empty() && std::all_of(arg.begin(), arg.end(), isPlain);
}

/// True for the text of a `Zone.Identifier` stream, which Windows adds to a file from another computer, when it names
/// the internet zone (3) or a less trusted one.
inline bool NamesInternetZone(const std::string& zoneIdentifier) {
    static const std::string kKey = "zoneid=";
    const std::size_t key = ToLowerAsciiCopy(zoneIdentifier).find(kKey);
    const std::size_t digit = key + kKey.size();
    return key != std::string::npos && digit < zoneIdentifier.size() && zoneIdentifier[digit] >= '3' &&
           zoneIdentifier[digit] <= '9';
}

/// The folders to search, in the order CreateProcessW uses minus the current directory: the app's own, the system
/// and Windows folders, then PATH. `pathVariable` is the raw `;`-separated value; an entry may be in quotes, and a
/// quoted entry may hold a `;`.
inline std::vector<std::wstring> TrustedFolders(const std::wstring& appFolder, const std::wstring& systemFolder,
                                                const std::wstring& windowsFolder, const std::wstring& pathVariable) {
    std::vector<std::wstring> folders;
    const auto add = [&folders](const std::wstring& folder) {
        if (IsFullyQualified(folder)) {
            folders.push_back(folder);
        }
    };
    add(appFolder);
    add(systemFolder);
    add(windowsFolder);
    // A quote without a partner means nothing; taken for an opening one it would swallow every entry after it.
    const bool paired = std::count(pathVariable.begin(), pathVariable.end(), L'"') % 2 == 0;
    std::wstring entry;
    bool quoted = false;
    for (const wchar_t c : pathVariable) {
        if (c == L'"') {
            quoted = paired && !quoted;
        } else if (c == L';' && !quoted) {
            add(entry);
            entry.clear();
        } else {
            entry.push_back(c);
        }
    }
    add(entry);
    return folders;
}

/// The full path of the first `folder\name` that `isFile` accepts, or "" when there is none or `name` is not a bare
/// name. A name without a dot is tried with each of `extensions` in turn within a folder, never as it is.
template <typename IsFile>
std::wstring FindInFolders(const std::wstring& name, const std::vector<std::wstring>& folders,
                           std::initializer_list<const wchar_t*> extensions, IsFile isFile) {
    if (!IsBareName(name)) {
        return std::wstring();
    }
    const bool hasExtension = name.find(L'.') != std::wstring::npos;
    for (const std::wstring& folder : folders) {
        std::wstring base = folder;
        if (base.empty() || !IsSeparator(base.back())) {
            base.push_back(L'\\');
        }
        base += name;
        if (hasExtension) {
            if (isFile(base)) {
                return base;
            }
            continue;
        }
        for (const wchar_t* extension : extensions) {
            const std::wstring candidate = base + extension;
            if (isFile(candidate)) {
                return candidate;
            }
        }
    }
    return std::wstring();
}

} // namespace executable_search
} // namespace smatchet
