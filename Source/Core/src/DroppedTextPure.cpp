#include "DroppedTextPure.h"

#include "ClipboardImagePure.h"
#include "TextMatchPure.h"
#include "Tracker/UrlTokenBreakPure.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace smatchet {
namespace droptext {

namespace {

bool IsAsciiAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

bool IsSchemeChar(char c) { return IsAsciiAlpha(c) || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.'; }

char AsciiLower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

// The length of the RFC 3986 scheme that starts `entry` when "://" follows it, else 0.
std::size_t SchemeBeforeSlashes(const std::string& entry) {
    if (entry.empty() || !IsAsciiAlpha(entry[0])) {
        return 0;
    }
    std::size_t i = 1;
    while (i < entry.size() && IsSchemeChar(entry[i])) {
        ++i;
    }
    return entry.compare(i, 3, "://") == 0 ? i : 0;
}

bool SchemeIs(const std::string& entry, std::size_t schemeLen, const char* lowerName) {
    const std::size_t nameLen = std::strlen(lowerName);
    if (schemeLen != nameLen) {
        return false;
    }
    for (std::size_t i = 0; i < nameLen; ++i) {
        if (AsciiLower(entry[i]) != lowerName[i]) {
            return false;
        }
    }
    return true;
}

bool IsValidUtf8(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size()) {
        std::size_t len = 1;
        if (textmatch::DecodeUtf8(s.data() + i, s.size() - i, len) >= textmatch::kInvalidByteBase) {
            return false;
        }
        i += len;
    }
    return true;
}

bool HasControlByte(const std::string& entry) {
    for (const char c : entry) {
        const unsigned char b = static_cast<unsigned char>(c);
        if (b < 0x20u || b == 0x7Fu) {
            return true;
        }
    }
    return false;
}

bool IsAcceptableLinkEntry(const std::string& entry) {
    return entry.size() <= kMaxDroppedEntryBytes && !HasControlByte(entry) && IsValidUtf8(entry);
}

} // namespace

DropKind ChooseDropKind(bool hasHdrop, bool hasUrlW, bool hasUnicodeText) {
    if (hasHdrop) {
        return DropKind::Files;
    }
    if (hasUrlW || hasUnicodeText) {
        return DropKind::Text;
    }
    return DropKind::None;
}

std::uint32_t ChooseDropEffect(std::uint32_t allowed, DropKind kind) {
    const bool copy = (allowed & kEffectCopy) != 0u;
    if (kind == DropKind::Files) {
        return copy ? kEffectCopy : 0u;
    }
    if (kind == DropKind::Text) {
        if (copy) {
            return kEffectCopy;
        }
        return (allowed & kEffectLink) != 0u ? kEffectLink : 0u;
    }
    return 0u;
}

TextFormat ChooseTextFormat(bool hasUrlW, bool hasUnicodeText) {
    if (hasUrlW) {
        return TextFormat::UrlW;
    }
    return hasUnicodeText ? TextFormat::UnicodeText : TextFormat::None;
}

HoverDecision DecideHover(DropKind kind, std::uint32_t allowed, bool textAcceptable) {
    HoverDecision decision;
    if (kind == DropKind::Text) {
        decision.Effect = textAcceptable ? ChooseDropEffect(allowed, kind) : 0u;
        return decision; // a text drop never touches the file-drop seam
    }
    decision.Effect = ChooseDropEffect(allowed, kind);
    decision.Seam = decision.Effect != 0u ? FileSeamCall::Over : FileSeamCall::Leave;
    return decision;
}

DropDecision DecideDrop(DropKind kind, std::uint32_t offered, bool textAcceptable) {
    DropDecision decision;
    if (kind == DropKind::Text) {
        const std::uint32_t effect = textAcceptable ? ChooseDropEffect(offered, kind) : 0u;
        if (effect != 0u) {
            decision.Read = DropRead::Text;
            decision.Effect = effect;
        }
        return decision;
    }
    decision.SeamAfter = FileSeamCall::Leave;
    const std::uint32_t effect = ChooseDropEffect(offered, kind);
    if (kind == DropKind::Files && effect != 0u) {
        decision.Read = DropRead::Files;
        decision.Effect = effect;
    }
    return decision;
}

bool DecodeUtf16TextBlock(const unsigned char* data, std::size_t size, std::string& outUtf8, bool& outTruncated) {
    outUtf8.clear();
    outTruncated = false;
    if (data == nullptr) {
        return size == 0u;
    }
    const std::size_t readBytes = std::min(size, kMaxDropTextBlockBytes);
    std::vector<std::uint16_t> units(readBytes / 2u);
    if (!units.empty()) {
        std::memcpy(units.data(), data, units.size() * sizeof(std::uint16_t));
    }
    const auto nul = std::find(units.begin(), units.end(), static_cast<std::uint16_t>(0u));
    std::size_t count = static_cast<std::size_t>(nul - units.begin());
    if (nul == units.end() && size > kMaxDropTextBlockBytes) {
        outTruncated = true;
        if (count > 0u && units[count - 1u] >= 0xD800u && units[count - 1u] <= 0xDBFFu) {
            --count;
        }
    }
    if (!clipboard::Utf16ToUtf8Strict(units.data(), count, outUtf8)) {
        outUtf8.clear();
        outTruncated = false;
        return false;
    }
    if (outUtf8.size() > kMaxDroppedTextBytes) {
        outUtf8.resize(textmatch::CapAtCharBoundary(outUtf8.data(), outUtf8.size(), kMaxDroppedTextBytes));
        outTruncated = true;
    }
    return true;
}

DroppedEntrySplit SplitDroppedEntries(std::vector<std::string> entries) {
    DroppedEntrySplit split;
    for (std::string& entry : entries) {
        const std::size_t schemeLen = SchemeBeforeSlashes(entry);
        if (HasControlByte(entry)) {
            ++split.Skipped; // a control byte can hide a scheme or forge a second entry: never a path, never a link
            continue;
        }
        if (schemeLen == 0u) {
            split.Paths.push_back(std::move(entry));
            continue;
        }
        const bool web = SchemeIs(entry, schemeLen, "http") || SchemeIs(entry, schemeLen, "https");
        if (!web || !IsAcceptableLinkEntry(entry)) {
            ++split.Skipped;
            continue;
        }
        // One entry is one URL, whatever it holds: GLFW on X11 has already percent-decoded it, so a space or a
        // quote that was %20 or %22 is back, and the link parser (which reads free text) would end the URL there.
        entry = jira_links::EncodeUrlTokenBreaks(entry);
        const std::size_t separator = split.LinkText.empty() ? 0u : 1u;
        // One byte stays in reserve for the newline that closes a cut text.
        if (split.Truncated || split.LinkText.size() + separator + entry.size() > kMaxDroppedTextBytes - 1u) {
            split.Truncated = true;
            continue;
        }
        if (separator != 0u) {
            split.LinkText.push_back('\n');
        }
        split.LinkText += entry;
    }
    // The cut is on an entry boundary, so the last entry kept is whole: the newline after it tells the link
    // parser so, which otherwise drops a link that touches the end of a cut text.
    if (split.Truncated && !split.LinkText.empty()) {
        split.LinkText.push_back('\n');
    }
    return split;
}

} // namespace droptext
} // namespace smatchet
