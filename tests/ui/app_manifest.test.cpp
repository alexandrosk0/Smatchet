// The manifest of the Windows app (Source/Standalone/smatchet.manifest): without it in the program, the narrow calls
// of a library read a path in the ANSI code page.
#if defined(SMATCHET_BUILD_UI_TESTS)

#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#if defined(_WIN32) && defined(_MSC_VER)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#endif

extern "C" void SmatchetRegisterAppManifestTests(ImGuiTestEngine* engine) {
#if defined(_WIN32) && defined(_MSC_VER)
    ImGuiTest* codePage = IM_REGISTER_TEST(engine, "AppManifest", "NarrowCallsTakeUtf8");
    codePage->TestFunc = [](ImGuiTestContext* ctx) {
        (void)ctx;
        IM_CHECK_EQ(GetACP(), static_cast<UINT>(CP_UTF8)); // Windows 10 1903 or later
    };
    ImGuiTest* settings = IM_REGISTER_TEST(engine, "AppManifest", "ProgramHoldsOurSettingsAndTheLinkersOwn");
    settings->TestFunc = [](ImGuiTestContext* ctx) {
        (void)ctx;
        const HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(24)); // 24: RT_MANIFEST
        IM_CHECK(resource != nullptr);
        const HGLOBAL loaded = LoadResource(nullptr, resource);
        IM_CHECK(loaded != nullptr);
        const void* const bytes = LockResource(loaded);
        IM_CHECK(bytes != nullptr);
        const std::string text(static_cast<const char*>(bytes), SizeofResource(nullptr, resource));
        IM_CHECK_NO_RET(text.find(">true</") != std::string::npos && text.find("longPathAware") != std::string::npos);
        IM_CHECK_NO_RET(text.find("PerMonitorV2") != std::string::npos);
        IM_CHECK_NO_RET(text.find("requestedExecutionLevel") != std::string::npos);
    };
#else
    (void)engine;
#endif
}

#endif // SMATCHET_BUILD_UI_TESTS
