// Which local file an icon path may name (FieldIconPathConfine.h): from its text, and once links are followed.
#include "FieldIconPathConfine.h"

#include <doctest/doctest.h>

#include <map>
#include <string>
#include <vector>

using smatchet::icon_path::ConfineIconPath;
using smatchet::icon_path::IsInFolder;
using smatchet::icon_path::LexicallyNormal;
using smatchet::icon_path::NamesDevice;
using smatchet::icon_path::RealPathInside;

namespace {

#if defined(_WIN32)
const char* const kScripts = "C:\\app\\Scripts";
const char* const kAssets = "C:\\app\\";
#else
const char* const kScripts = "/app/Scripts";
const char* const kAssets = "/app/";
#endif

std::string Confine(const std::string& path) { return ConfineIconPath(path, kScripts, kAssets); }

// What a disk with these links answers. A path without a link resolves to itself.
struct FakeDisk {
    std::map<std::string, std::string> Links;

    std::string Real(const std::string& path, const std::string& scripts, const std::string& assets) const {
        return RealPathInside(path, scripts, assets, [this](const std::string& asked) {
            const std::map<std::string, std::string>::const_iterator link = Links.find(LexicallyNormal(asked));
            return LexicallyNormal(link == Links.end() ? asked : link->second);
        });
    }
    std::string Real(const std::string& path) const { return Real(path, kScripts, kAssets); }
};

std::string InScripts(const std::string& relative) { return LexicallyNormal(std::string(kScripts) + "/" + relative); }

} // namespace

TEST_CASE("icon path: a file in the scripts folder is found by its relative or full path") {
    CHECK(Confine("art/high.png") == InScripts("art/high.png"));
    CHECK(Confine("Scripts/art/high.png") == InScripts("art/high.png"));
    CHECK(Confine("scripts/art/./x/../high.png") == InScripts("art/high.png"));
    CHECK(Confine(InScripts("art/high.png")) == InScripts("art/high.png"));
    // "ScriptsOld" only starts like the folder's name: it is a folder of its own inside Scripts.
    CHECK(Confine("ScriptsOld/a.png") == InScripts("ScriptsOld/a.png"));
}

TEST_CASE("icon path: a file in the asset folder is found by its full path") {
    const std::string wanted = LexicallyNormal(std::string(kAssets) + "fonts/a.png");
    CHECK(Confine(wanted) == wanted);
    CHECK(ConfineIconPath(wanted, std::string(), kAssets) == wanted);
}

TEST_CASE("icon path: a path outside both folders is refused from its text") {
    std::vector<std::string> outside = {
        "/etc/x.png", "../../outside.png", "Scripts/../../outside.png", "art/../../../x.png", "/", "//host/share/x.png",
    };
#if defined(_WIN32)
    outside.push_back("\\\\host\\share\\x.png");
    outside.push_back("\\\\?\\UNC\\host\\share\\x.png");
    outside.push_back("\\\\?\\C:\\other\\x.png");
    outside.push_back("\\\\.\\pipe\\x");
    outside.push_back("Scripts\\\\\\host\\share\\x.png");
    outside.push_back("D:\\x.png");
    outside.push_back("D:x.png");
    outside.push_back("\\x.png");
    outside.push_back("C:\\app2\\x.png");
    outside.push_back("art/COM1.png");
#else
    outside.push_back("/app2/x.png");
    outside.push_back("/app/../etc/x.png");
#endif
    for (const std::string& path : outside) {
        CAPTURE(path);
        CHECK(Confine(path).empty());
    }
}

TEST_CASE("icon path: a device name is recognised in any component") {
    for (const char* path : {"NUL", "art/COM1.png", "art\\lpt9", "aux.tar.png", "con/x.png",
                             "C:\\app\\Scripts\\prn .png", "nul:stream", "CONIN$", "com\xC2\xB9.png"}) {
        CAPTURE(path);
        CHECK(NamesDevice(path));
    }
    for (const char* path :
         {"", "art/com.png", "com10.png", "com0.png", "console.png", "null.png", "x.nul", "lpt/1.png"}) {
        CAPTURE(path);
        CHECK_FALSE(NamesDevice(path));
    }
}

TEST_CASE("icon path: a very long path is refused") {
    CHECK_FALSE(Confine(std::string(150, 'a') + ".png").empty());
    CHECK(Confine(std::string(5000, 'a') + ".png").empty());
}

TEST_CASE("icon path: a link inside a folder that leads out of it is refused") {
    FakeDisk disk;
    const std::string path = InScripts("link/x.png");
    CHECK(disk.Real(path) == path);
    disk.Links[path] = "/etc/x.png";
    CHECK(disk.Real(path).empty());
    disk.Links[path] = InScripts("real/x.png");
    CHECK(disk.Real(path) == InScripts("real/x.png"));
}

TEST_CASE("icon path: a folder that is itself reached through a link still works") {
    FakeDisk disk;
    const std::string real = LexicallyNormal("/real/Scripts");
    disk.Links[LexicallyNormal(kScripts)] = real;
    disk.Links[InScripts("a.png")] = real + "/a.png";
    CHECK(disk.Real(InScripts("a.png"), kScripts, std::string()) == LexicallyNormal(real + "/a.png"));
}

TEST_CASE("icon path: nothing is allowed without a folder, for an empty path, or when the lookup fails") {
    CHECK(ConfineIconPath("a.png", std::string(), std::string()).empty());
    CHECK(ConfineIconPath("a.png", std::string(), kAssets).empty()); // relative paths belong to the scripts folder
    CHECK(Confine(std::string()).empty());
    CHECK(Confine(std::string("a.png\0/../../x", 14)).empty());
    const FakeDisk disk;
    CHECK(disk.Real(std::string()).empty());
    CHECK(disk.Real(InScripts("a.png"), std::string(), std::string()).empty());
    CHECK(RealPathInside(InScripts("a.png"), kScripts, kAssets, [](const std::string&) {
              return std::string();
          }).empty());
}

TEST_CASE("icon path: folder containment compares whole names, without case") {
    CHECK(IsInFolder("/app/Scripts/a", "/APP/scripts/"));
    CHECK(IsInFolder("/app", "/app/"));
    CHECK_FALSE(IsInFolder("/app2/a", "/app"));
    CHECK_FALSE(IsInFolder("/ap", "/app"));
    CHECK_FALSE(IsInFolder("/app", ""));
    CHECK_FALSE(IsInFolder("/app", "/"));
    CHECK_FALSE(IsInFolder("C:\\Windows\\x.png", "C:\\")); // an app unpacked in the root of a drive
    CHECK_FALSE(IsInFolder("C:/Windows/x.png", "c:"));
    CHECK(IsInFolder("C:\\Scripts\\x.png", "C:\\Scripts\\"));
    CHECK_FALSE(IsInFolder("", "/app"));
}
