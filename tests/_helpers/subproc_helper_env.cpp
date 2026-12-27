// Test helper: prints the value of the environment variable named by argv[1] and exits 0, or exits 3 when it is
// not set.
//
// Used by tests/Core/P4AnnotateE2E.test.cpp, standing in for p4: which of the parent's secrets reach it (#3155), and
// by tests/Core/ChildProcessSpawn.test.cpp (#2908). On Windows the value is read as UTF-16 and printed as UTF-8, so
// it does not depend on the system code page.

#include <cstdio>
#include <cstdlib>

#if defined(_WIN32)
#include <string>
#include <windows.h>
#endif

int main(int argc, char** argv) {
    if (argc < 2) {
        return 3;
    }
#if defined(_WIN32)
    const std::string ascii(argv[1]);
    const wchar_t* const wide = _wgetenv(std::wstring(ascii.begin(), ascii.end()).c_str());
    char utf8[4096] = {};
    if (wide == nullptr || WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, sizeof(utf8), nullptr, nullptr) <= 0) {
        return 3;
    }
    const char* const value = utf8;
#else
    const char* const value = std::getenv(argv[1]);
    if (value == nullptr) {
        return 3;
    }
#endif
    std::fputs(value, stdout);
    return 0;
}
