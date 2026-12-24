#pragma once

// Pure (ImGui-free) decision + arithmetic helpers extracted from
// SmatchetAiAssistantUi.cpp during the function-size decomposition. Keeping
// these as free functions in a header lets the doctest rig
// (AiAssistantUiDetail.test.cpp) pin every branch without dragging ImGui or the
// SmatchetAiAssistantUi TU's namespace-private statics into the test binary.
// Behaviour is byte-identical to the inline arithmetic the draw functions used
// before the split — this is a mechanical extraction, not a logic change.

#include "AiContextBuilder.h"
#include "AiTypes.h"
#include "GridPane.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace smatchet {
namespace ai {

/// Visible-row count for the pinned-bookmarks strip, capped at maxVisibleRows.
/// Mirrors the `(std::min)(static_cast<int>(pinnedCount), limits::Get().AiPinnedRowsVisibleMax)`
/// inline computed in both DrawPinStripIfAny and DrawHistoryArea so the two
/// layouts stay in lock-step.
inline int AiPinStripVisibleRows(long pinnedCount, int maxVisibleRows) {
    if (pinnedCount <= 0) {
        return 0;
    }
    const int asInt = static_cast<int>(pinnedCount);
    return asInt < maxVisibleRows ? asInt : maxVisibleRows;
}

/// Reserved pixel height for the pin strip given the visible-row count, the
/// per-row frame-with-spacing height, and the inter-item spacing. Returns 0
/// when nothing is pinned (no layout reservation). Matches the height the strip
/// child uses internally plus one ItemSpacing.y of separation.
inline float AiPinStripReservedHeight(int visibleRows, float frameHeightWithSpacing, float itemSpacingY) {
    if (visibleRows <= 0) {
        return 0.0f;
    }
    return frameHeightWithSpacing * static_cast<float>(visibleRows) + 4.0f + itemSpacingY;
}

/// Realised scroll-body height for the history child: total avail minus the
/// header, input, error-strip and pin-strip reservations, floored at 80px so a
/// tall toolbar never collapses the scroll region to nothing.
inline float AiHistoryBodyHeight(float availY, float headerH, float inputH, float errorStripH, float pinStripH) {
    const float remaining = availY - headerH - inputH - errorStripH - pinStripH;
    return (std::max)(80.0f, remaining);
}

/// Bytes dropped when a paste / splice would push the chat-input text past the
/// fixed InputText buffer cap. `requestedTextLen` is the would-be text length in
/// bytes (excluding the NUL), `bufCapBytes` is the buffer's total capacity in
/// bytes (capacity+1, i.e. ImGui's BufSize — includes the NUL slot). The usable
/// text room is `bufCapBytes - 1`; anything beyond that is silently clamped by
/// ImGui, so this returns the count the user lost (0 when nothing was dropped or
/// inputs are degenerate). Pure so AiAssistantUiDetail.test.cpp can pin the
/// boundary without an ImGui context — see the CallbackResize wiring in
/// SmatchetAiAssistantUi.cpp::InputBufferResizeCallback.
inline std::size_t AiTruncatedPasteDroppedBytes(int requestedTextLen, int bufCapBytes) {
    if (requestedTextLen <= 0 || bufCapBytes <= 1) {
        return 0;
    }
    const int usable = bufCapBytes - 1; // reserve the NUL terminator slot
    if (requestedTextLen <= usable) {
        return 0;
    }
    return static_cast<std::size_t>(requestedTextLen - usable);
}

/// How many bytes of `text` (`len` bytes) to keep so that at most `maxBytes` remain and no UTF-8 character
/// is cut in half: a cut that lands inside a character moves back to that character's first byte. Text that
/// already fits is kept whole.
inline std::size_t AiUtf8KeepBytes(const char* text, std::size_t len, std::size_t maxBytes) {
    if (text == nullptr || len <= maxBytes) {
        return text == nullptr ? 0 : len;
    }
    std::size_t cut = maxBytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    return cut;
}

/// One line that names a pinned message: its first 80 bytes with line breaks and tabs as single spaces, and "..."
/// when more follows. Never cuts a UTF-8 character.
inline std::string AiPinPreview(const std::string& body) {
    constexpr std::size_t kMax = 80;
    std::string preview;
    preview.reserve(kMax + 4);
    for (const char c : body) {
        if (preview.size() > kMax) {
            break;
        }
        if (c != '\n' && c != '\r' && c != '\t') {
            preview.push_back(c);
        } else if (!preview.empty() && preview.back() != ' ') {
            preview.push_back(' ');
        }
    }
    if (preview.size() > kMax) {
        preview.resize(AiUtf8KeepBytes(preview.data(), preview.size(), kMax));
        preview.append("...");
    }
    return preview;
}

/// Adds the turns of `current`, which no file has, after the `loaded` rows, each with row id -1 (not stored yet).
/// Returns the index of the first one added.
inline std::size_t AiAppendUnstoredTurns(std::vector<AiMessage>& loaded, std::vector<std::int64_t>& rowIds,
                                         const std::vector<AiMessage>& current) {
    const std::size_t firstNew = loaded.size();
    loaded.insert(loaded.end(), current.begin(), current.end());
    rowIds.resize(loaded.size(), -1);
    return firstNew;
}

/// Whether the chat history keeps following its newest line.
struct AiTailFollow {
    bool armed = true;        ///< follow the end while content grows
    bool scrollToEnd = false; ///< scroll to the end this frame
};

/// One frame of tail following. `expectedScrollY` is where the view should be if nobody moved it: the
/// position asked for on the previous frame, else the one seen then. A view above it (allowing for the end
/// itself having moved up) was scrolled up by the user, which stops the following until they come back to
/// the end or a send arms it again. Content growing under an unmoved view keeps it. Coming down to within
/// `endSlack` counts as the end: turns out of view have estimated heights, so the end moves a little when they
/// come into view, under a user who had just reached it.
inline AiTailFollow AiDecideTailFollow(bool armed, float scrollY, float scrollMax, float expectedScrollY,
                                       float endSlack) {
    AiTailFollow out;
    const bool atEnd = scrollMax <= 0.0f || scrollY >= scrollMax - 1.0f;
    const bool movedUp = scrollY < (std::min)(expectedScrollY, scrollMax) - 1.0f;
    const bool cameDown = scrollY > expectedScrollY + 1.0f && scrollY >= scrollMax - endSlack;
    out.armed = atEnd || cameDown || (armed && !movedUp);
    out.scrollToEnd = out.armed && !atEnd;
    return out;
}

/// Maps the persisted `cfg.AiProviderKind` int onto the AiProvider enum,
/// clamping any out-of-range value to OpenAi (same policy as
/// AiPrefsValidator::ClampProvider).
inline AiProvider AiResolveProvider(int providerKind) { return AiProviderFromKind(providerKind); }

/// Result of resolving the per-turn model picker against the active provider's
/// catalog. `useFreeformInput` is true when the catalog is empty OR the saved
/// override doesn't match any catalog entry (so the UI shows a free-form
/// InputText rather than silently displaying `<default model>` over a hidden
/// non-catalog override). `comboIndex` is the 1-based catalog index (0 ==
/// `<default model>` sentinel) for the Combo path.
struct AiModelComboResolution {
    bool useFreeformInput = false;
    int comboIndex = 0;
};

/// Resolve the model Combo selection. `catalogIds` is the active provider's
/// catalog in display order; `savedModelId` is the persisted per-turn override
/// (empty == inherit default). Behaviour mirrors the inline resolution in
/// SmatchetDrawAiAssistantPanel's per-turn model row.
inline AiModelComboResolution AiResolveModelCombo(const std::vector<std::string>& catalogIds,
                                                  const std::string& savedModelId) {
    AiModelComboResolution out;
    out.useFreeformInput = catalogIds.empty();
    out.comboIndex = 0;
    if (!savedModelId.empty() && !catalogIds.empty()) {
        for (std::size_t i = 0; i < catalogIds.size(); ++i) {
            if (catalogIds[i] == savedModelId) {
                out.comboIndex = 1 + static_cast<int>(i);
                return out;
            }
        }
        // Saved override is not in the catalog (stale provider switch / custom
        // id). Fall back to free-form so the UI reflects what Send will use.
        out.useFreeformInput = true;
    }
    return out;
}

/// Combo index (0..3) for the saved reasoning-effort id. `effortId` matches one
/// of {"", "low", "medium", "high"}; anything unrecognised (including the empty
/// default) maps to index 0 (`<default effort>`).
inline int AiEffortComboIndex(const std::string& effortId) {
    static const char* kIds[] = {"", "low", "medium", "high"};
    for (int i = 1; i < 4; ++i) {
        if (effortId == kIds[i]) {
            return i;
        }
    }
    return 0;
}

/// Points the ticket blocks of the AI context at what `pane` shows. The grid's selected rows are SHOWN-row
/// indices: positions in `pane.filteredIndices`, which leaves out the rows the search box and hide-parents
/// dropped, never in `cachedSortedIndices`. The values in it index `pane.ticketsSnapshot`, the snapshot the
/// pane drew. `inputs` borrows from `pane`, so it must not outlive it.
inline void AiUsePaneRows(AiContextBuilder::Inputs& inputs, const GridPane& pane) {
    inputs.Tickets = pane.ticketsSnapshot;
    inputs.SortedIndices = &pane.filteredIndices;
    inputs.SelectedRows = &pane.gridState.RectSel.Rows;
    inputs.ActiveIssueId = pane.gridState.ActiveIssueId;
    // The rows in the order shown, from the top; AiContextBuilder::RowsCap() bounds how many are sent.
    inputs.VisibleRows = &pane.filteredIndices;
}

/// Copy-toast fade-out alpha. Full opacity until the final `fadeOutMs`, then a
/// linear ramp to 0 as `remainingMs` approaches 0. Clamped to [0,1].
inline float AiToastAlpha(long long remainingMs, long long fadeOutMs) {
    if (fadeOutMs <= 0) {
        return 1.0f;
    }
    if (remainingMs >= fadeOutMs) {
        return 1.0f;
    }
    if (remainingMs <= 0) {
        return 0.0f;
    }
    return static_cast<float>(remainingMs) / static_cast<float>(fadeOutMs);
}

/// Session-only override recording which side bar the assistant panel ACTUALLY docked
/// into after ApplyAssistantDocking issued a dock write. -1 = it reached the requested
/// side, so `cfg.AssistantPanelOnSecondarySide` is the truth again; 0 = primary,
/// 1 = secondary when the fallback fired because the requested side bar was not live.
/// This value must NEVER be written back into the config. `kSecondarySideBar` is cut by
/// no DockBuilder call and is absent from the embedded default ini, so a stored
/// `AssistantPanelOnSecondarySide = true` fell back to primary on the first frame; the
/// old code persisted that fallback, destroying the preference — and the swap button is
/// disabled in exactly that state, so there was no way back through the UI. Keeping the
/// fallback session-only means the stored preference is honoured again the moment a real
/// secondary node exists.
inline int AiAssistantSideFallbackAfterDock(bool wantSecondary, bool landedSecondary) {
    if (wantSecondary == landedSecondary) {
        return -1;
    }
    return landedSecondary ? 1 : 0;
}

/// Re-derive the session-only fallback from where the panel is ACTUALLY docked after Begin
/// (#2171). A `SetNextWindowDockID(..., ImGuiCond_FirstUseEver)` write is a no-op for a window
/// restored from imgui.ini (ImGui strips FirstUseEver from its dock-allow flags), so recording
/// the fallback from the write's TARGET lied whenever the write did not land: the panel sat
/// ini-docked on one side while the swap button described the other, and its first click
/// re-docked the panel to where it already was. `dockedInPrimary` / `dockedInSecondary` are
/// the live answer (the window's dock node is inside that side bar); when it is in neither —
/// floating, or dragged into some other node — the previous value is kept, because there is no
/// side to report and the pending re-dock will resolve it.
inline int AiAssistantSideFallbackFromLiveDock(bool wantSecondary, bool dockedInPrimary, bool dockedInSecondary,
                                               int current) {
    if (!dockedInPrimary && !dockedInSecondary) {
        return current;
    }
    return AiAssistantSideFallbackAfterDock(wantSecondary, dockedInSecondary);
}

/// Side the panel is EFFECTIVELY on this frame — what the swap button's label, its
/// tooltip and any other side-dependent chrome must read. The session-only fallback
/// above wins while it is set; otherwise the persisted preference does.
inline bool AiAssistantEffectiveOnSecondary(bool persistedOnSecondary, int sideFallback) {
    if (sideFallback < 0) {
        return persistedOnSecondary;
    }
    return sideFallback == 1;
}

/// True while a request to put the caret in the message box, made on frame `requestFrame`, is
/// still young enough to act on. `requestFrame < 0` means no request. The bound keeps a request
/// that could not land (its dock tab never came to the front) from moving the caret on some
/// later frame the user did not ask on.
inline bool AiCaretRequestFresh(int requestFrame, int nowFrame, int maxAgeFrames) {
    return requestFrame >= 0 && nowFrame >= requestFrame && nowFrame - requestFrame <= maxAgeFrames;
}

/// The window the keyboard goes back to when Esc leaves the message box, as it stands while the panel
/// is hidden (closed, or behind another tab of its dock). `windowId` is the window noted so far, 0 for
/// none. It is kept only while a request to put the caret in the box is still under way: that request
/// is about to bring the panel forward. Otherwise it is forgotten (0): the user has moved on, and an
/// Esc pressed in the box much later must not move the keyboard to a window they left long ago.
inline unsigned int AiFocusReturnWindowWhileHidden(unsigned int windowId, bool caretRequestFresh) {
    return caretRequestFresh ? windowId : 0u;
}

} // namespace ai
} // namespace smatchet
