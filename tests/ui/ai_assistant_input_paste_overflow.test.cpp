// ai_assistant_input_paste_overflow.test.cpp — bucket-E ASan regression for
// Issue #1699: pasting > cap bytes into the Assistant chat input must NOT
// overflow the fixed process-static buffer.
//
// THE BUG: the chat input used ImGuiInputTextFlags_CallbackResize to learn about an over-cap paste. That
// flag DISABLES ImGui's insert-time cut to the room left (STB_TEXTEDIT_INSERTCHARS), and the callback left
// BufSize enlarged, so the apply step copied the full paste into the fixed cap-byte buffer.
//
// NOW: SmatchetAiAssistantUi.cpp does not pass CallbackResize. ImGui cuts the insert itself, on a whole
// character, and a CallbackCharFilter callback counts what went in, for the "Paste truncated" message.
//
// THIS TEST replicates that ImGui interaction (a fixed cap-byte buffer, the same flags, a counting callback)
// and pastes 2*cap-1 bytes. PASS CONDITION: under AddressSanitizer there is no report, the buffer holds
// exactly cap-1 bytes + NUL, and the callback counted the whole paste.
//
// Drift warning: the production buffer and callback are anonymous-namespace and unreachable from here. IF
// YOU CHANGE the flags of ##AiAssistantInput, update this replica. The live panel is covered by the
// OverlongPaste cases in ai_chat_panel.test.cpp.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_AI)

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstring>

namespace {

// TU-local global (ASan instruments globals with redzones, so an over-cap write
// past index kCap-1 lands in a redzone and is caught) — mirrors the production
// buffer being a process-static std::array.
constexpr int kCap = 8 * 1024; // == SmatchetAiAssistantUi.cpp kInputBufCap
char g_pasteBuf[kCap] = {0};
int g_acceptedBytes = 0;

// Replica of SmatchetAiAssistantUi.cpp:CountAcceptedInputBytes.
int CountAcceptedBytesReplica(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackCharFilter) {
        char utf8[5];
        g_acceptedBytes += ImTextCharToUtf8(utf8, data->EventChar);
    }
    return 0; // keep the character
}

void DrawPasteReplica() {
    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_CtrlEnterForNewLine | ImGuiInputTextFlags_CallbackCharFilter;
    const float h = ImGui::GetTextLineHeight() * 3.0f;
    ImGui::InputTextMultiline("##AiAssistantInput", g_pasteBuf, kCap, ImVec2(-1.0f, h), flags,
                              &CountAcceptedBytesReplica);
}

void RegisterPasteOverflowVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiAssistant", "AssistantInput_OverCapPasteDoesNotOverflow");

    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) {
        ImGui::SetNextWindowSize(ImVec2(480, 140), ImGuiCond_Appearing);
        if (ImGui::Begin("SmatchetTest::AssistantPasteOverflow", nullptr,
                         ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
            DrawPasteReplica();
        }
        ImGui::End();
    };

    t->TestFunc = [](ImGuiTestContext* ctx) {
        std::memset(g_pasteBuf, 0, kCap);
        g_acceptedBytes = 0;

        // A paste TWICE the buffer capacity — the exact over-cap scenario #1699
        // is about (the truncation toast is meant to report it, not corrupt memory).
        static char huge[2 * kCap];
        std::memset(huge, 'A', sizeof(huge) - 1);
        huge[sizeof(huge) - 1] = '\0';
        ImGui::SetClipboardText(huge);

        ctx->SetRef("SmatchetTest::AssistantPasteOverflow");
        ctx->Yield();
        ctx->Yield();

        ctx->ItemClick("##AiAssistantInput");
        // Ctrl+V routes the clipboard text into a single InsertChars.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield();
        ctx->Yield();

        // The whole paste was seen, and only what fits was kept. (ASan is the oracle for the memory-safety
        // half; these assert the observable clamp.)
        IM_CHECK_EQ(g_acceptedBytes, 2 * kCap - 1);
        IM_CHECK_EQ(std::strlen(g_pasteBuf), static_cast<std::size_t>(kCap - 1));
        IM_CHECK_EQ(g_pasteBuf[kCap - 1], '\0');
    };
}

} // namespace

extern "C" void SmatchetRegisterAiAssistantInputPasteOverflowTests(ImGuiTestEngine* engine) {
    RegisterPasteOverflowVariant(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_AI
