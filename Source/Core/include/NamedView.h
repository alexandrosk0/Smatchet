#pragma once

// What a view with a fixed list of issues names. Tracker/NamedIssueView.h reads one from a query; this header holds the
// value alone, for the headers below the tracker layer.

#include <string>
#include <vector>

namespace smatchet {
namespace named_view {

enum class NamedViewKind : unsigned char {
    NotNamed,  ///< an ordinary query, whatever it says
    Named,     ///< exactly the form BuildNamedQuery writes
    Malformed, ///< has a place, but not that form: refused, never read as an ordinary query
};

struct NamedView {
    NamedViewKind Kind = NamedViewKind::NotNamed;
    std::vector<std::string> Keys; ///< in the order of the query, no two alike without regard to case
    std::string Place;
};

} // namespace named_view
} // namespace smatchet
