// Compiled once per case by CMakeLists.txt beside this file; never linked or run. Each SMATCHET_CASE_* holds one
// mistake the compiler must refuse. With no case defined the file must compile: that control run shows that a refusal
// comes from the mistake and not from a broken include.

#include "CompilerAttributes.h"

#include <cstdio>

#if defined(__clang__) || defined(__GNUC__)
#include "Logger.h"
#include "SmatchetLocalization.h"
#if defined(SMATCHET_TEST_HAS_IMGUI)
#include "SmatchetLocalizedImGui.h"
#endif

SMATCHET_NODISCARD bool MustUse();
class SMATCHET_NODISCARD MustUseType {};
MustUseType MakeMustUse();

void Checked(long status, const char* text) {
    LOG_WARN("no arguments");
    LOG_WARN("HTTP %ld for %s", status, text);
    std::printf("%s", SmatchetLocalization::Format("key", "HTTP %ld", status));
    std::printf(SmatchetLocalization::TranslateSourceAsFormat("HTTP %ld"), status);
    static_cast<void>(MustUse());
    static_cast<void>(MakeMustUse());
#if defined(SMATCHET_TEST_HAS_IMGUI)
    SmatchetLocalizedImGui::Text("HTTP %ld", status);
    SmatchetLocalizedImGui::TextColored(ImVec4(), "HTTP %ld", status);
#endif

#if defined(SMATCHET_CASE_LOG_WRONG_TYPE)
    LOG_WARN("HTTP %d", status);
#elif defined(SMATCHET_CASE_LOG_MISSING_ARGUMENT)
    LOG_WARN("HTTP %ld for %s", status);
#elif defined(SMATCHET_CASE_LOG_NOT_A_LITERAL)
    LOG_WARN(text, status);
#elif defined(SMATCHET_CASE_LOCALIZED_WRONG_TYPE)
    SmatchetLocalization::Format("key", "HTTP %d", status);
#elif defined(SMATCHET_CASE_TRANSLATED_WRONG_TYPE)
    std::printf(SmatchetLocalization::TranslateSourceAsFormat("HTTP %d"), status);
#elif defined(SMATCHET_CASE_IMGUI_WRONG_TYPE)
    SmatchetLocalizedImGui::Text("HTTP %d", status);
#elif defined(SMATCHET_CASE_IMGUI_COLORED_WRONG_TYPE)
    SmatchetLocalizedImGui::TextColored(ImVec4(), "HTTP %d", status);
#elif defined(SMATCHET_CASE_RESULT_DISCARDED)
    MustUse();
#elif defined(SMATCHET_CASE_CLASS_DISCARDED)
    MakeMustUse();
#endif
}
#else
// MSVC checks the C runtime's own functions only (see CompilerAttributes.h).
SMATCHET_PRINTF_LIKE(1, 2) void Declared(const char* fmt, ...);
SMATCHET_NODISCARD bool MustUse();

void Checked(long status, const char* text) {
    std::printf("HTTP %ld for %s", status, text);
#if defined(SMATCHET_CASE_CRT_WRONG_TYPE)
    std::printf("HTTP %d", text);
#elif defined(SMATCHET_CASE_CRT_MISSING_ARGUMENT)
    std::printf("HTTP %ld for %s", status);
#endif
}
#endif
