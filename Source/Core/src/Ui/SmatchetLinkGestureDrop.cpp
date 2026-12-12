// SmatchetLinkGestureDrop.cpp — the one pending-text slot of the Jira link gesture (Ui/SmatchetLinkGesture.h).
// Plain file-static state, no ImGui, no platform header. UI thread only.

#include "Ui/SmatchetLinkGesture.h"

#include "DroppedTextPure.h"
#include "Logger.h"
#include "Tracker/JiraLinkGesturePure.h"
#include "Ui/LinkGestureSession.h"

#include <cstddef>
#include <utility>

namespace smatchet {
namespace ui {

static_assert(droptext::kMaxDroppedTextBytes == jira_links::kMaxTextBytes,
              "a dropped text and the link parser read the same number of bytes");

namespace {

struct LinkTextSlot {
    std::string Text;
    linkgesture::Source From = linkgesture::Source::Paste;
    bool Truncated = false;
    bool Pending = false;
};

LinkTextSlot& Slot() {
    static LinkTextSlot slot;
    return slot;
}

int& DrawDepth() {
    static int depth = 0;
    return depth;
}

bool& DropAcceptableFlag() {
    static bool acceptable = false;
    return acceptable;
}

/// Cuts `text` to kMaxTextBytes, backing off to a UTF-8 code-point boundary. True when anything was cut.
bool CutToLimit(std::string& text) {
    if (text.size() <= jira_links::kMaxTextBytes) {
        return false;
    }
    std::size_t cut = jira_links::kMaxTextBytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    text.resize(cut);
    return true;
}

void Keep(std::string utf8, bool truncated, linkgesture::Source from, const char* what) {
    LinkTextSlot& slot = Slot();
    if (slot.Pending) {
        LOG_DEBUG("link gesture: %s of %zu byte(s) refused, a text is already pending", what, utf8.size());
        return;
    }
    if (utf8.empty()) {
        return;
    }
    const bool cut = CutToLimit(utf8);
    slot.Text = std::move(utf8);
    slot.From = from;
    slot.Truncated = truncated || cut;
    slot.Pending = true;
}

} // namespace

void PostLinkTextDrop(std::string utf8, bool truncatedAtSource) {
    if (!LinkTextDropAcceptable()) {
        LOG_DEBUG("link gesture: drop of %zu byte(s) refused, the window does not take a drop now", utf8.size());
        return;
    }
    Keep(std::move(utf8), truncatedAtSource, linkgesture::Source::Drop, "drop");
}

bool OsDropAcceptable() { return DrawDepth() == 0; }

bool LinkTextDropAcceptable() { return OsDropAcceptable() && DropAcceptableFlag(); }

void PostLinkTextPaste(std::string utf8, bool truncated) {
    Keep(std::move(utf8), truncated, linkgesture::Source::Paste, "paste");
}

bool LinkTextPending() { return Slot().Pending; }

bool TakeLinkText(std::string& out, linkgesture::Source& outSource, bool& outTruncated) {
    LinkTextSlot& slot = Slot();
    if (!slot.Pending) {
        return false;
    }
    out = std::move(slot.Text);
    outSource = slot.From;
    outTruncated = slot.Truncated;
    slot = LinkTextSlot();
    return true;
}

void SetLinkTextDropAcceptable(bool acceptable) { DropAcceptableFlag() = acceptable; }

DrawScope::DrawScope() { ++DrawDepth(); }

DrawScope::~DrawScope() { --DrawDepth(); }

} // namespace ui
} // namespace smatchet
