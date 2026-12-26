#pragma once

// TrackerFieldOptionLookup — find an option in a field's option tree, children included. Shared by the
// payload path and the display path so both resolve a value to the same option. Pure, header-only.

#include "Tracker/TrackerFieldSchema.h"

#include <algorithm>
#include <string>
#include <vector>

namespace tracker_field_options {

inline const TrackerFieldOption* FindById(const std::vector<TrackerFieldOption>& options, const std::string& id) {
    for (const TrackerFieldOption& option : options) {
        if (option.HasId(id)) {
            return &option;
        }
        if (const TrackerFieldOption* nested = FindById(option.Children, id)) {
            return nested;
        }
    }
    return nullptr;
}

inline const TrackerFieldOption* FindByName(const std::vector<TrackerFieldOption>& options, const std::string& name) {
    for (const TrackerFieldOption& option : options) {
        if (option.HasName(name)) {
            return &option;
        }
        if (const TrackerFieldOption* nested = FindByName(option.Children, name)) {
            return nested;
        }
    }
    return nullptr;
}

/// True when another option than `found` (the FindByName match) has the same name but a different id.
inline bool IsNameShared(const std::vector<TrackerFieldOption>& options, const std::string& name,
                         const TrackerFieldOption& found) {
    return std::any_of(options.begin(), options.end(), [&](const TrackerFieldOption& option) {
        return (option.HasName(name) && option.Id != found.Id) || IsNameShared(option.Children, name, found);
    });
}

/// Id-preferred: a full id pass before any name match, so a component literally named "10033" cannot
/// shadow the option whose id is 10033.
inline const TrackerFieldOption* FindByIdOrName(const std::vector<TrackerFieldOption>& options,
                                                const std::string& idOrName) {
    if (const TrackerFieldOption* byId = FindById(options, idOrName)) {
        return byId;
    }
    return FindByName(options, idOrName);
}

/// True when `text` is no option's id but the name of several options with different ids: picking one could be wrong.
inline bool IsAmbiguousName(const std::vector<TrackerFieldOption>& options, const std::string& text) {
    const TrackerFieldOption* const found = FindByIdOrName(options, text);
    return found != nullptr && !found->HasId(text) && IsNameShared(options, text, *found);
}

} // namespace tracker_field_options
