#ifndef SMATCHET_ATTACHMENT_OPEN_POLICY_PURE_H
#define SMATCHET_ATTACHMENT_OPEN_POLICY_PURE_H

// Pure C++14, header-only, no platform headers. Decides what "open this attachment" may do with a file
// another person attached to a ticket. The operating system's open verb (ShellExecuteW, open, xdg-open,
// FPlatformProcess::LaunchFileInDefaultExternalApplication) runs whatever a file's extension maps to, so a
// ticket author who attaches `build_log.txt.lnk`, `repro.hta` or `fix.exe` would get code running as the
// user from one click on "Open selected". The file name is the uploader's, and the download carries no
// browser-style warning.
//
// The rule is an allow-list, not a block-list: only the types listed below, which viewers display and do
// not run, go to the open verb. Every other name is shown in its folder, where the user decides with the
// operating system's own prompts. A block-list of "dangerous" extensions is never complete: Windows keeps
// gaining ones that run (`.appref-ms`, `.settingcontent-ms`, `.library-ms`, a registered `{CLSID}`
// suffix), and an unknown extension must not default to "run it".
//
// The extension is the text after the last dot once trailing dots and spaces are dropped, as Windows
// drops them when it resolves a name (`a.exe.` and `a.exe ` are `a.exe`). It is matched ASCII
// case-insensitively. Header-only so the Unreal plugin shares the same check through its curated include
// set.

#include <cstddef>
#include <string>

namespace smatchet {
namespace attachments {

enum class AttachmentOpenVerdict {
    OpenInViewer,   // a display-only document, image, media or archive type: hand it to the open verb
    RevealInFolder, // any other type: show the file in its folder and launch nothing
    RevealUnmarked, // a display-only type whose viewer protects the user only from a file marked as downloaded, and
                    // this copy could not be marked: show it in its folder
};

inline const char* AttachmentOpenVerdictName(AttachmentOpenVerdict v) {
    switch (v) {
    case AttachmentOpenVerdict::OpenInViewer:
        return "open-in-viewer";
    case AttachmentOpenVerdict::RevealUnmarked:
        return "reveal-unmarked";
    case AttachmentOpenVerdict::RevealInFolder:
        break;
    }
    return "reveal-in-folder";
}

/// The lower-cased extension of `fileName` without its dot; empty when the name has none. A byte outside
/// ASCII letters and digits anywhere in the extension yields an empty result, so such a name never
/// matches the allow-list.
inline std::string AttachmentOpenExtension(const std::string& fileName) {
    std::size_t end = fileName.size();
    while (end > 0 && (fileName[end - 1] == '.' || fileName[end - 1] == ' ')) {
        --end;
    }
    // The extension belongs to the last path component only.
    std::size_t start = end;
    while (start > 0 && fileName[start - 1] != '/' && fileName[start - 1] != '\\') {
        --start;
    }
    std::size_t dot = end;
    while (dot > start && fileName[dot - 1] != '.') {
        --dot;
    }
    if (dot == start) {
        return std::string(); // no dot in the component
    }
    std::string extension;
    extension.reserve(end - dot);
    for (std::size_t i = dot; i < end; ++i) {
        const char c = fileName[i];
        if (c >= 'A' && c <= 'Z') {
            extension.push_back(static_cast<char>(c - 'A' + 'a'));
        } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            extension.push_back(c);
        } else {
            return std::string();
        }
    }
    return extension;
}

/// OpenInViewer only for an extension on the display-only allow-list; RevealInFolder for everything else,
/// a missing extension included. Takes a bare file name or a full path; only the last component counts.
///
/// `markedAsDownload` is false when the copy could not be given the mark a browser puts on a download (a FAT, exFAT
/// or network volume has no place for it). Pictures, plain text, sound and video still open then: their viewers do
/// nothing different for a marked file. A document or archive does not (RevealUnmarked): Office opens a marked one in
/// Protected View, and unpacking a marked archive marks what comes out of it.
inline AttachmentOpenVerdict ClassifyAttachmentForOpen(const std::string& fileNameOrPath,
                                                       bool markedAsDownload = true) {
    // Types a viewer displays. Left out on purpose: anything that runs or scripts (exe, lnk, hta, js, bat,
    // ps1, msi, jar, ...), macro-capable office formats (doc, xls, ppt, rtf, docm, xlsm, pptm), markup a
    // browser would run from a local path (html, htm, svg, xml, mht), and disk images (iso, img, vhd).
    struct DisplayOnlyType {
        const char* extension;
        bool needsDownloadMark;
    };
    static const DisplayOnlyType kDisplayOnly[] = {
        // images
        {"png", false},
        {"jpg", false},
        {"jpeg", false},
        {"gif", false},
        {"bmp", false},
        {"webp", false},
        {"tif", false},
        {"tiff", false},
        // text
        {"txt", false},
        {"log", false},
        {"md", true},
        {"csv", true},
        {"tsv", true},
        {"json", true},
        // documents
        {"pdf", true},
        {"docx", true},
        {"xlsx", true},
        {"pptx", true},
        {"odt", true},
        {"ods", true},
        {"odp", true},
        // audio and video
        {"mp3", false},
        {"wav", false},
        {"ogg", false},
        {"flac", false},
        {"m4a", false},
        {"mp4", false},
        {"m4v", false},
        {"webm", false},
        {"mov", false},
        {"mkv", false},
        {"avi", false},
        // archives: opening one lists its contents and runs nothing
        {"zip", true},
        {"7z", true},
        {"gz", true},
        {"tar", true},
    };
    const std::size_t slash = fileNameOrPath.find_last_of("/\\");
    const std::string fileName = slash == std::string::npos ? fileNameOrPath : fileNameOrPath.substr(slash + 1);
    // A colon in the name selects an NTFS alternate data stream (`a.txt:evil.exe`); the cache never
    // stores one.
    if (fileName.find(':') != std::string::npos) {
        return AttachmentOpenVerdict::RevealInFolder;
    }
    const std::string extension = AttachmentOpenExtension(fileName);
    if (extension.empty()) {
        return AttachmentOpenVerdict::RevealInFolder;
    }
    for (const DisplayOnlyType& allowed : kDisplayOnly) {
        if (extension == allowed.extension) {
            return markedAsDownload || !allowed.needsDownloadMark ? AttachmentOpenVerdict::OpenInViewer
                                                                  : AttachmentOpenVerdict::RevealUnmarked;
        }
    }
    return AttachmentOpenVerdict::RevealInFolder;
}

/// The directory part of `filePath` (no trailing separator), accepting both separators; empty when the
/// path has no directory part. Used to show a withheld attachment in its folder.
inline std::string AttachmentContainingFolder(const std::string& filePath) {
    const std::size_t slash = filePath.find_last_of("/\\");
    if (slash == std::string::npos) {
        return std::string();
    }
    // Keep a root ("/" or "C:\") whole.
    if (slash == 0 || (slash == 2 && filePath[1] == ':')) {
        return filePath.substr(0, slash + 1);
    }
    return filePath.substr(0, slash);
}

} // namespace attachments
} // namespace smatchet

#endif // SMATCHET_ATTACHMENT_OPEN_POLICY_PURE_H
