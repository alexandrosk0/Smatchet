#include "LinearMentionPure.h"

#include "MarkdownConvert.h" // RewriteMentionTokens
#include "UuidPure.h"

#include <algorithm>
#include <cstring>

namespace smatchet {
namespace linear {

namespace {

const char* const kSite = "https://linear.app/";
const char* const kProfiles = "/profiles/";

bool IsAsciiAlnum(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

bool IsOneOf(char c, const char* set) { return c != '\0' && std::strchr(set, c) != nullptr; }

// The end of the letters, digits and bytes of `extra` that start at `pos`.
std::size_t SkipWord(const std::string& s, std::size_t pos, const char* extra) {
    while (pos < s.size() && (IsAsciiAlnum(s[pos]) || IsOneOf(s[pos], extra))) {
        ++pos;
    }
    return pos;
}

// True when what stands at `pos` could be read as more of the address that ends there. Punctuation could not if a blank
// or the end of the text follows it; `_` and `~` can be the last letters of a name, so emphasis right around a mention
// is given up for the right person.
bool RunsIntoAddress(const std::string& s, std::size_t pos) {
    while (pos < s.size() && IsOneOf(s[pos], ".,:!?*)")) {
        ++pos;
    }
    return pos < s.size() && !IsOneOf(s[pos], " \t\r\n");
}

// The end of the profile address that starts at `pos`, where kSite stands; npos when it is another address.
// `nameStart` receives where its last part begins. A dot at the end belongs to the sentence.
std::size_t ProfileAddressEnd(const std::string& s, std::size_t pos, std::size_t& nameStart) {
    const std::size_t workspace = pos + std::strlen(kSite);
    const std::size_t workspaceEnd = SkipWord(s, workspace, "-_");
    if (workspaceEnd == workspace || s.compare(workspaceEnd, std::strlen(kProfiles), kProfiles) != 0) {
        return std::string::npos;
    }
    nameStart = workspaceEnd + std::strlen(kProfiles);
    std::size_t end = SkipWord(s, nameStart, "-_.%~");
    while (end > nameStart && s[end - 1] == '.') {
        --end;
    }
    // A question mark that nothing follows ends the sentence.
    const bool goesOn = end < s.size() && (IsOneOf(s[end], "/#") || (s[end] == '?' && RunsIntoAddress(s, end)));
    return end == nameStart || goesOn ? std::string::npos : end;
}

// Where the text of the link whose `](` ends `out` begins (its `[`), or npos.
std::size_t LinkStart(const std::string& out) {
    constexpr std::size_t kMaxLinkText = 256; // so that a text full of "](" is not searched over and over
    if (out.size() < 2 || out.compare(out.size() - 2, 2, "](") != 0) {
        return std::string::npos;
    }
    const std::size_t from = out.size() - 2;
    for (std::size_t back = 1; back <= kMaxLinkText && back <= from && out[from - back] != '\n'; ++back) {
        if (out[from - back] == '[') {
            return from - back;
        }
    }
    return std::string::npos;
}

} // namespace

bool IsProfileAddress(const std::string& text) {
    constexpr std::size_t kMaxAddressLength = 512; // it is put into the text once for every mention
    std::size_t nameStart = 0;
    return text.size() <= kMaxAddressLength && text.compare(0, std::strlen(kSite), kSite) == 0 &&
           ProfileAddressEnd(text, 0, nameStart) == text.size();
}

std::vector<std::string> MentionedPeople(const std::string& markdown) {
    std::vector<std::string> ids;
    MarkdownConvert::RewriteMentionTokens(
        markdown, [&ids](const std::string& /*plainName*/, const std::string& id, char /*next*/, std::string& /*out*/) {
            if (ids.size() < kMaxMentionedPeople && IsUuid(id) && std::find(ids.begin(), ids.end(), id) == ids.end()) {
                ids.push_back(id);
            }
        });
    return ids;
}

std::string MentionTokensToAddresses(const std::string& markdown,
                                     const std::function<std::string(const std::string& id)>& addressOf,
                                     UnknownMention unknown) {
    std::vector<std::size_t> addressEnds; // in `text`
    const std::string text = MarkdownConvert::RewriteMentionTokens(
        markdown, [&](const std::string& plainName, const std::string& id, char /*next*/, std::string& out) {
            const std::string address = addressOf(id);
            if (!address.empty()) {
                if (!out.empty() && !IsOneOf(out.back(), " \t\r\n(*_~")) {
                    out += ' ';
                }
                out += address;
                addressEnds.push_back(out.size());
            } else if (unknown == UnknownMention::Keep) {
                out += "[" + plainName + "](mention:" + id + ")";
            } else {
                // Without its '@' and any '/', so that a name cannot be read as a person or an address.
                const std::size_t start = out.size();
                out.append(plainName, 1, std::string::npos);
                std::replace(out.begin() + static_cast<std::ptrdiff_t>(start), out.end(), '/', ' ');
            }
        });
    std::string spaced;
    spaced.reserve(text.size() + addressEnds.size());
    std::size_t copied = 0;
    for (const std::size_t end : addressEnds) {
        spaced.append(text, copied, end - copied);
        if (RunsIntoAddress(text, end)) {
            spaced += ' ';
        }
        copied = end;
    }
    return spaced.append(text, copied, std::string::npos);
}

std::string ProfileAddressesToNames(const std::string& markdown) {
    std::string out;
    std::size_t copied = 0;
    std::size_t at = markdown.find(kSite);
    while (at != std::string::npos) {
        std::size_t nameStart = 0;
        const std::size_t end = ProfileAddressEnd(markdown, at, nameStart);
        std::size_t next = at + 1;
        if (end != std::string::npos) {
            out.append(markdown, copied, at - copied);
            copied = end;
            // A link gives way too. Its text is dropped: anybody can write another person's name there.
            const std::size_t link = end < markdown.size() && markdown[end] == ')' ? LinkStart(out) : std::string::npos;
            if (link != std::string::npos) {
                out.erase(link);
                ++copied;
            }
            out += '@';
            out.append(markdown, nameStart, end - nameStart);
            next = copied;
        }
        at = markdown.find(kSite, next);
    }
    return out.append(markdown, copied, std::string::npos);
}

} // namespace linear
} // namespace smatchet
