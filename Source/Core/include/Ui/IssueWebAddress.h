#pragma once

#include "CachedTicketTypes.h"

#include <string>

/// The web page of `ticket`: the address the tracker sent with it (Linear does, and its workspace name is known nowhere
/// else), else the one `build` makes from its key.
template <typename Build> std::string IssueWebAddress(const CachedTicket& ticket, const Build& build) {
    std::string stored = ticket.GetFieldValue("url");
    return stored.empty() ? build(ticket.id) : stored;
}
