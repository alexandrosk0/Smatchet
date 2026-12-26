#pragma once

#include "QuerySuggestTypes.h"

#include <cstddef>
#include <string>
#include <tuple>
#include <utility>

/// What one suggestion list was built from. The catalogs are compared by address and size: they are only ever replaced
/// whole, so a refresh always brings another address (see QuerySuggestMemo for the frame rule that keeps this true).
struct QuerySuggestInputs {
    int Kind = 0;
    std::string Text;
    int Cursor = 0;
    int SelectionStart = 0;
    int SelectionEnd = 0;
    const void* Fields = nullptr;
    std::size_t FieldCount = 0;
    const void* Users = nullptr;
    std::size_t UserCount = 0;

    bool operator==(const QuerySuggestInputs& other) const { return Tied() == other.Tied(); }

  private:
    std::tuple<const int&, const int&, const int&, const int&, const void* const&, const std::size_t&,
               const void* const&, const std::size_t&, const std::string&>
    Tied() const {
        return std::tie(Kind, Cursor, SelectionStart, SelectionEnd, Fields, FieldCount, Users, UserCount, Text);
    }
};

/// Keeps the last suggestion list, so a frame in which nothing changed does not walk every user of the site again. The
/// list is reused only in the frame it was last used in and the next one: after a pause a freed catalog's address
/// could belong to another catalog. UI thread only.
class QuerySuggestMemo {
  public:
    /// Copies the kept list into `out` and `meta`, or calls `build(out, meta)` and keeps what it filled.
    template <typename Build>
    void Fill(int frame, QuerySuggestInputs inputs, QuerySuggestBuild& out, QuerySuggestMeta& meta,
              const Build& build) {
        const bool recent = valid_ && (frame == lastFrame_ || frame == lastFrame_ + 1);
        if (!recent || !(inputs == inputs_)) {
            valid_ = false; // a build that throws leaves nothing to reuse
            build_ = QuerySuggestBuild();
            meta_ = QuerySuggestMeta();
            build(build_, meta_);
            inputs_ = std::move(inputs);
            valid_ = true;
        }
        lastFrame_ = frame;
        out = build_;
        meta = meta_;
    }

  private:
    bool valid_ = false;
    int lastFrame_ = 0;
    QuerySuggestInputs inputs_;
    QuerySuggestBuild build_;
    QuerySuggestMeta meta_;
};
