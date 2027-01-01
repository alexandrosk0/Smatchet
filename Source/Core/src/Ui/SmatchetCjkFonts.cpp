#include "Ui/SmatchetCjkFonts.h"

#include "Logger.h"
#include "SmatchetImGuiFonts.h"
#include "Ui/CjkFontFilesPure.h"

#include "imgui.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <ghc/filesystem.hpp>

#include <chrono>
#include <cstddef>
#include <exception>
#include <future>
#include <string>
#include <utility>
#include <vector>

namespace {

using FontBytes = std::vector<char>;

struct CjkFontState {
    bool enabled = false;
    bool noneFound = false;       // a read ended without one usable file
    bool rebuild = false;         // the atlas does not match `enabled` and `files` yet
    std::vector<FontBytes> files; // the atlas points into these: freed only right after it was cleared
    std::future<std::vector<FontBytes>> reading;
};

CjkFontState& State() {
    static CjkFontState s_state;
    return s_state;
}

std::string UserLanguage() {
#if defined(_WIN32)
    switch (PRIMARYLANGID(GetUserDefaultUILanguage())) {
    case LANG_JAPANESE:
        return "ja";
    case LANG_KOREAN:
        return "ko";
    default:
        break;
    }
#endif
    return std::string();
}

// A font file above this is not one of ours: the largest of them is about 20 MB.
const std::streamoff kMaxFontBytes = 64 * 1024 * 1024;
const std::streamoff kMinFontBytes = 1024; // cut off: ImGui asserts on a file too short to be a font

FontBytes ReadFontFile(const std::string& path) {
    /* PILLAR2_WORKER_ONLY */ // est-latency: ~50ms — only reached through the std::async in StartReading.
    // ghc stream: the path is UTF-8, and a narrow std::ifstream would read it in the Windows code page.
    ghc::filesystem::ifstream in(ghc::filesystem::path(path), std::ios::binary | std::ios::ate);
    const std::streamoff size = in ? static_cast<std::streamoff>(in.tellg()) : 0;
    if (size < kMinFontBytes || size > kMaxFontBytes) {
        return FontBytes();
    }
    FontBytes bytes(static_cast<std::size_t>(size));
    in.seekg(0);
    if (!in.read(bytes.data(), size)) {
        return FontBytes();
    }
    return bytes;
}

std::vector<FontBytes> ReadFontFiles(const std::vector<std::string>& paths) {
    std::vector<FontBytes> out;
    for (const std::string& path : paths) {
        FontBytes bytes = ReadFontFile(path);
        if (!bytes.empty()) {
            out.push_back(std::move(bytes));
        }
    }
    return out;
}

void StartReading(CjkFontState& state) {
    std::vector<std::string> paths = smatchet::ui::CjkFontFiles(UserLanguage());
    for (std::string& path : paths) {
        path = SmatchetSystemFontPath(path.c_str());
    }
    try {
        state.reading = std::async(std::launch::async, [paths]() { return ReadFontFiles(paths); });
    } catch (const std::exception& ex) {
        LOG_WARN("CJK fonts: could not start reading them: %s", ex.what());
    }
}

void TakeFinishedRead(CjkFontState& state) {
    if (!state.reading.valid() || state.reading.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }
    std::future<std::vector<FontBytes>> done = std::move(state.reading);
    try {
        std::vector<FontBytes> files = done.get();
        state.noneFound = files.empty();
        if (!state.enabled) {
            return; // switched off again meanwhile
        }
        LOG_INFO("CJK fonts: %d font file(s) read", static_cast<int>(files.size()));
        state.files = std::move(files);
        state.rebuild = !state.files.empty();
    } catch (const std::exception& ex) {
        LOG_WARN("CJK fonts: reading them failed: %s", ex.what());
    }
}

} // namespace

void SmatchetSetCjkGlyphs(bool enabled) {
    CjkFontState& state = State();
    if (state.enabled == enabled) {
        return;
    }
    state.enabled = enabled;
    // The files outlive a quick off and on: they are freed with the next rebuild.
    state.rebuild = !state.files.empty();
    if (enabled && state.files.empty() && !state.reading.valid()) {
        StartReading(state);
    }
}

bool SmatchetCjkFontsAvailable() {
#if defined(_WIN32)
    return !State().noneFound;
#else
    return false;
#endif
}

void SmatchetJoinCjkFontRead() {
    CjkFontState& state = State();
    if (state.reading.valid()) {
        state.reading.wait();
    }
}

#if defined(SMATCHET_BUILD_UI_TESTS)
bool SmatchetCjkFontsReadingForTest() { return State().reading.valid(); }
#endif

bool SmatchetTakeCjkFontRebuild() {
    CjkFontState& state = State();
    TakeFinishedRead(state);
    return std::exchange(state.rebuild, false);
}

void SmatchetReleaseUnusedCjkFonts() {
    CjkFontState& state = State();
    if (!state.enabled) {
        std::vector<FontBytes>().swap(state.files);
    }
}

void SmatchetMergeCjkFonts(ImGuiIO& io, float fontSizePixels) {
    CjkFontState& state = State();
    if (!state.enabled || io.Fonts->Fonts.empty()) {
        return;
    }
    // The built-in font sizes itself, and ImGui then wants no size from what is merged into it.
    const bool sizedByAtlas = (io.Fonts->Fonts.back()->Flags & ImFontFlags_ImplicitRefSize) != 0;
    const float size = sizedByAtlas ? 0.0f : fontSizePixels;
    for (FontBytes& bytes : state.files) {
        ImFontConfig cfg;
        cfg.MergeMode = true;
        cfg.Flags = ImFontFlags_NoLoadError;
        cfg.PixelSnapH = true;
        cfg.FontDataOwnedByAtlas = false;
        // Glyphs are drawn into the atlas the first time a text needs them, so no range is listed.
        if (io.Fonts->AddFontFromMemoryTTF(bytes.data(), static_cast<int>(bytes.size()), size, &cfg) == nullptr) {
            LOG_WARN("CJK fonts: one of the font files could not be used");
        }
    }
}
