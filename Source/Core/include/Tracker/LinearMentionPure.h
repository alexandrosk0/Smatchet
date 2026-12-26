#ifndef SMATCHET_LINEAR_MENTION_PURE_H
#define SMATCHET_LINEAR_MENTION_PURE_H

// Mentions in Linear's Markdown. Linear has no syntax for one: it makes a mention of a person's plain profile address
// (`https://linear.app/<workspace>/profiles/<name>`) when a comment or a description is saved. A mention token
// (`[@Name](mention:<id>)`) holds the person's id instead, so it needs that address before it is sent.

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace smatchet {
namespace linear {

/// The most people LinearClient looks up for one text, the most Linear gives in one answer.
constexpr std::size_t kMaxMentionedPeople = 250;

/// True when all of `text` is a person's profile address of a sensible length, so it can stand in Markdown as it is.
bool IsProfileAddress(const std::string& text);

/// The ids of the mention tokens outside code, each once, at most kMaxMentionedPeople. Only UUIDs: Linear refuses a
/// request that asks for anything else.
std::vector<std::string> MentionedPeople(const std::string& markdown);

/// What becomes of a token whose address is not known.
enum class UnknownMention {
    Keep,     ///< the token stays, to be looked up when the text is sent
    PlainName ///< the name without `@`, and with blanks for `/`
};

/// Puts `addressOf(id)` in the place of every mention token outside code; empty means unknown.
/// Text that could be read as more of an address is set apart from it by a blank.
std::string MentionTokensToAddresses(const std::string& markdown,
                                     const std::function<std::string(const std::string& id)>& addressOf,
                                     UnknownMention unknown);

/// Turns every profile address, and every link to one, back into `@name` for reading.
std::string ProfileAddressesToNames(const std::string& markdown);

} // namespace linear
} // namespace smatchet

#endif // SMATCHET_LINEAR_MENTION_PURE_H
