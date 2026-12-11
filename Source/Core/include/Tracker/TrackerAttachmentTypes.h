#pragma once

#include <cstdint>
#include <string>

/// One attachment of a tracker issue, as an upload reply or an issue's attachment list reports it.
/// `Id` is empty when a 2xx upload reply could not be read (the file still landed); then `FileName` and
/// `SizeBytes` are the local name and size that were sent.
struct TrackerIssueAttachment {
    std::string Id;
    std::string FileName;
    std::uint64_t SizeBytes = 0;
    std::int64_t CreatedAtSec = 0;
};
