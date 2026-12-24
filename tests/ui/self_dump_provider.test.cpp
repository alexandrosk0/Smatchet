// debug.dump_self in a spawned instance (#2975). UI tests run in one (`cmd ui_test.run --spawn`), which boots through
// StandaloneAppBootstrap.cpp instead of main.cpp, so the writer has to be registered there as well.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "Diagnostics/SelfDump.h"

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

extern "C" void SmatchetRegisterSelfDumpProviderTests(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "Diagnostics", "SelfDump_SpawnedInstanceHasTheWriter");
    t->TestFunc = [](ImGuiTestContext*) {
#if defined(_WIN32)
        IM_CHECK(smatchet::diagnostics::HasSelfDumpProvider());
#else
        IM_CHECK(!smatchet::diagnostics::HasSelfDumpProvider()); // there is no writer to register
#endif
    };
}

#endif // SMATCHET_BUILD_UI_TESTS
