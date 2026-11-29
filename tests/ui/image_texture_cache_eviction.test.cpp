// image_texture_cache_eviction.test.cpp — bucket-E check that an evicted or released user texture is
// really freed by the live renderer backend (cache-hardening plan, FI-1; Q11).
//
// Why bucket E: the pure destroy state machine (Persistence/UserTextureDestroyPolicy.h) and the cache's
// bookkeeping are covered by doctests with a simulated backend. What only the real standalone renderer
// can prove is the other half of the contract: ImGui's atlas-only texture pass never promotes a user
// texture, so the app must walk it to WantDestroy itself, and the OpenGL3 backend (the standalone
// bucket-E renderer, `imgui_impl_opengl3`) must then free the GPU object and report Destroyed. Before
// FI-1 the texture stayed registered for the whole session.
//
// Q11 (does the harness renderer honour WantDestroy): yes. `ui_test.run` drives SmatchetStandalone, whose
// backend frees a user texture once `Status == WantDestroy && UnusedFrames > 0`. The DX12 build has no
// ui_test.run path (it only compiles these sources), so the FI-1 bucket-E case does exist.
//
// Determinism: counts and registry membership, never wall-clock. The test polls frame by frame with an
// upper bound instead of assuming how many frames the backend needs.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "Persistence/SmatchetImageTextureCache.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiContext::UserTextures
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace {

constexpr int kFramesBound = 120; ///< Generous: GL3 needs about three frames; this only bounds a failure.

// How many of `handed` ImGui still has registered. Reads ImGui's own user-texture list, which RegisterUserTexture /
// UnregisterUserTexture change at once; PlatformIO.Textures is only rebuilt from it at the next NewFrame, so it lags.
std::size_t RegisteredCount(const std::vector<ImTextureData*>& handed) {
    const ImVector<ImTextureData*>& all = ImGui::GetCurrentContext()->UserTextures;
    std::size_t found = 0;
    for (std::size_t i = 0; i < handed.size(); ++i) {
        for (int j = 0; j < all.Size; ++j) {
            if (all[j] == handed[i]) { // pointer identity only: a freed texture is never dereferenced
                ++found;
                break;
            }
        }
    }
    return found;
}

bool AllUploaded(const std::vector<ImTextureData*>& handed) {
    return std::all_of(handed.begin(), handed.end(),
                       [](const ImTextureData* tex) { return tex->Status == ImTextureStatus_OK; });
}

void RegisterEvictedUserTexturesAreFreed(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ImageTextureCache", "ReleasedUserTexturesAreFreedByTheBackend");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        // Let anything queued by earlier tests drain so the count below is ours alone.
        for (int i = 0; i < kFramesBound && SmatchetImageTextureCache::PendingDestroyCount() > 0; ++i) {
            ctx->Yield();
        }
        IM_CHECK_NO_RET(SmatchetImageTextureCache::PendingDestroyCount() == 0);

        constexpr int kTextures = 4;
        const std::vector<unsigned char> pixels(static_cast<std::size_t>(8) * 8 * 4, 0x7f);
        std::vector<ImTextureData*> handed;
        for (int i = 0; i < kTextures; ++i) {
            ImTextureData* tex = nullptr;
            std::string error;
            const bool created = SmatchetImageTextureCache::CreateUserTexture(pixels, 8, 8, tex, error);
            IM_CHECK_NO_RET(created);
            if (!created || tex == nullptr) {
                break; // never dereference a texture that was not created; the remaining checks then fail cleanly
            }
            handed.push_back(tex);
        }
        const bool allCreated = handed.size() == static_cast<std::size_t>(kTextures);
        IM_CHECK_NO_RET(allCreated);
        if (!allCreated) {
            // Release what was created (they are still WantCreate) and stop: the rest of the test counts on all of
            // them.
            for (std::size_t i = 0; i < handed.size(); ++i) {
                SmatchetImageTextureCache::QueueUserTextureDestroy(handed[i]);
            }
            return;
        }
        IM_CHECK_NO_RET(RegisteredCount(handed) == static_cast<std::size_t>(kTextures));

        // Let the backend upload them (WantCreate -> OK) so the destroy takes the real GPU path.
        for (int frame = 0; frame < kFramesBound && !AllUploaded(handed); ++frame) {
            ctx->Yield();
        }
        IM_CHECK_NO_RET(AllUploaded(handed));

        // Release them the way the attachment preview and the LRU eviction do.
        for (int i = 0; i < kTextures; ++i) {
            SmatchetImageTextureCache::QueueUserTextureDestroy(handed[static_cast<std::size_t>(i)]);
        }
        IM_CHECK_NO_RET(SmatchetImageTextureCache::PendingDestroyCount() == static_cast<std::size_t>(kTextures));

        // The per-frame tick plus the GL3 backend must walk every one to Destroyed and unregister it.
        for (int i = 0; i < kFramesBound && SmatchetImageTextureCache::PendingDestroyCount() > 0; ++i) {
            ctx->Yield();
        }
        IM_CHECK_NO_RET(SmatchetImageTextureCache::PendingDestroyCount() == 0);
        IM_CHECK_NO_RET(RegisteredCount(handed) == 0);
    };
}

} // namespace

extern "C" void SmatchetRegisterImageTextureCacheEvictionTests(ImGuiTestEngine* engine) {
    RegisterEvictedUserTexturesAreFreed(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
