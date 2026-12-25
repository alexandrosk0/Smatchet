// AttachmentOpenPolicyPure — which downloaded attachments "Open" may hand to the operating system's open
// verb. The name and the bytes are written by whoever attached the file, and the open verb runs whatever
// the extension maps to, so only a display-only type is opened; every other name is shown in its folder.

#include "AttachmentOpenPolicyPure.h"

#include <doctest/doctest.h>

#include <string>

using smatchet::attachments::AttachmentContainingFolder;
using smatchet::attachments::AttachmentOpenExtension;
using smatchet::attachments::AttachmentOpenVerdict;
using smatchet::attachments::AttachmentOpenVerdictName;
using smatchet::attachments::ClassifyAttachmentForOpen;

TEST_SUITE("AttachmentOpenPolicyPure") {

    TEST_CASE("display-only types open in the viewer, whatever the letter case") {
        const char* const viewable[] = {"shot.png",  "photo.JPG", "photo.jpeg", "anim.gif",  "notes.txt",
                                        "trace.log", "data.csv",  "report.pdf", "spec.docx", "sheet.xlsx",
                                        "deck.pptx", "clip.mp4",  "voice.mp3",  "logs.zip",  "dump.json",
                                        "README.md", "Mixed.PnG", "a.b.c.tiff", "x.7z",      "movie.webm"};
        for (const char* name : viewable) {
            CAPTURE(name);
            CHECK(ClassifyAttachmentForOpen(name) == AttachmentOpenVerdict::OpenInViewer);
        }
    }

    TEST_CASE("anything that runs, scripts, installs or redirects is shown in its folder" *
              doctest::test_suite("[high-risk]")) {
        const char* const refused[] = {// Windows: programs, installers, shortcuts, script hosts.
                                       "setup.exe", "run.com", "x.scr", "x.pif", "x.msi", "x.msix", "x.appx", "x.bat",
                                       "x.cmd", "x.ps1", "x.vbs", "x.vbe", "x.js", "x.jse", "x.wsf", "x.wsh", "x.hta",
                                       "x.lnk", "x.url", "x.cpl", "x.reg", "x.jar", "x.chm", "x.scf", "x.library-ms",
                                       "x.search-ms", "x.settingcontent-ms", "x.application",
                                       // Documents that carry code or fetch remote content when opened.
                                       "x.docm", "x.xlsm", "x.pptm", "x.doc", "x.xls", "x.rtf", "x.html", "x.htm",
                                       "x.svg", "x.xml", "x.mht", "x.iso", "x.img", "x.vhd", "x.one",
                                       // macOS and Linux.
                                       "x.app", "x.command", "x.dmg", "x.pkg", "x.terminal", "x.desktop", "x.sh",
                                       "x.AppImage", "x.deb", "x.rpm", "x.py", "x.pl", "x.rb",
                                       // Unknown and future types are refused by default: this is an allow-list.
                                       "x.unknownext", "x.zzz"};
        for (const char* name : refused) {
            CAPTURE(name);
            CHECK(ClassifyAttachmentForOpen(name) == AttachmentOpenVerdict::RevealInFolder);
        }
    }

    TEST_CASE("a copy that cannot be marked as a download still opens when its viewer ignores the mark" *
              doctest::test_suite("[high-risk]")) {
        for (const char* name : {"shot.png", "photo.JPG", "notes.txt", "trace.log", "clip.mp4", "voice.mp3"}) {
            CAPTURE(name);
            CHECK(ClassifyAttachmentForOpen(name, false) == AttachmentOpenVerdict::OpenInViewer);
        }
        // Protected View, and the marking of what an archive holds, depend on it.
        for (const char* name : {"spec.docx", "sheet.xlsx", "data.csv", "report.pdf", "logs.zip", "README.md"}) {
            CAPTURE(name);
            CHECK(ClassifyAttachmentForOpen(name, false) == AttachmentOpenVerdict::RevealUnmarked);
        }
        CHECK(ClassifyAttachmentForOpen("setup.exe", false) == AttachmentOpenVerdict::RevealInFolder);
        CHECK(std::string(AttachmentOpenVerdictName(AttachmentOpenVerdict::RevealUnmarked)) == "reveal-unmarked");
    }

    TEST_CASE("only the real, final extension counts" * doctest::test_suite("[high-risk]")) {
        // A double extension: the last one is what the OS acts on.
        CHECK(ClassifyAttachmentForOpen("invoice.pdf.exe") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(ClassifyAttachmentForOpen("invoice.pdf.lnk") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(ClassifyAttachmentForOpen("photo.png.js") == AttachmentOpenVerdict::RevealInFolder);
        // Windows drops trailing dots and spaces when it resolves a name, so `a.exe.` IS `a.exe`.
        CHECK(ClassifyAttachmentForOpen("a.exe.") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(ClassifyAttachmentForOpen("a.exe . .") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(AttachmentOpenExtension("a.PNG. ") == "png");
        // An alternate data stream after an allowed-looking name.
        CHECK(ClassifyAttachmentForOpen("a.png:evil.exe") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(ClassifyAttachmentForOpen("a.exe:x.png") == AttachmentOpenVerdict::RevealInFolder);
        // No extension, dot-only, empty: nothing to judge by, so not opened.
        CHECK(ClassifyAttachmentForOpen("README") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(ClassifyAttachmentForOpen(".") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(ClassifyAttachmentForOpen("") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(ClassifyAttachmentForOpen("name.") == AttachmentOpenVerdict::RevealInFolder);
        // An extension that is not plain ASCII letters and digits is not on any list.
        CHECK(AttachmentOpenExtension("a.p\xD0\xBDg").empty()); // Cyrillic letter inside "png"
        CHECK(ClassifyAttachmentForOpen("a.p\xD0\xBDg") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(ClassifyAttachmentForOpen("a.png\xE2\x80\xAE") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(ClassifyAttachmentForOpen("a.pn g") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(ClassifyAttachmentForOpen(std::string("a.png\0.exe", 10)) == AttachmentOpenVerdict::RevealInFolder);
    }

    TEST_CASE("a full path is judged by its last component") {
        CHECK(ClassifyAttachmentForOpen("/home/u/.cache/ab12/shot.png") == AttachmentOpenVerdict::OpenInViewer);
        CHECK(ClassifyAttachmentForOpen("C:\\Users\\u\\AppData\\ab12\\shot.png") ==
              AttachmentOpenVerdict::OpenInViewer); // the drive colon is not a stream separator
        CHECK(ClassifyAttachmentForOpen("C:\\Users\\u\\AppData\\ab12\\run.exe") ==
              AttachmentOpenVerdict::RevealInFolder);
        CHECK(ClassifyAttachmentForOpen("/tmp/folder.png/payload") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(ClassifyAttachmentForOpen("/tmp/folder.png/") == AttachmentOpenVerdict::RevealInFolder);
        CHECK(AttachmentOpenExtension("/a.b/c") == "");
        CHECK(AttachmentOpenExtension("C:\\a.b\\c.TXT") == "txt");
    }

    TEST_CASE("the containing folder is the directory part, with a root kept whole") {
        CHECK(AttachmentContainingFolder("/home/u/cache/ab12/x.exe") == "/home/u/cache/ab12");
        CHECK(AttachmentContainingFolder("C:\\Users\\u\\ab12\\x.exe") == "C:\\Users\\u\\ab12");
        CHECK(AttachmentContainingFolder("C:/Users/u\\ab12/x.exe") == "C:/Users/u\\ab12");
        CHECK(AttachmentContainingFolder("/x.exe") == "/");
        CHECK(AttachmentContainingFolder("C:\\x.exe") == "C:\\");
        CHECK(AttachmentContainingFolder("x.exe").empty()); // no directory part: nothing to show
        CHECK(AttachmentContainingFolder("").empty());
    }

    TEST_CASE("verdict names are stable for logs") {
        CHECK(std::string(AttachmentOpenVerdictName(AttachmentOpenVerdict::OpenInViewer)) == "open-in-viewer");
        CHECK(std::string(AttachmentOpenVerdictName(AttachmentOpenVerdict::RevealInFolder)) == "reveal-in-folder");
    }
}
