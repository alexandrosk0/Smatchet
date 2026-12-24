#include "AttachmentStagingPure.h"

#include "AttachmentCachePure.h"
#include "Json/BoundedJsonParse.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <exception>
#include <limits>

namespace smatchet {
namespace staging {

namespace {

bool IsLowerHex(const std::string& s, std::size_t len) {
    if (s.size() != len) {
        return false;
    }
    for (const char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

bool IsSlash(char c, bool windowsRules) { return c == '/' || (windowsRules && c == '\\'); }

bool IsDriveAbsolute(const std::string& p) {
    return p.size() >= 3 && ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':' &&
           (p[2] == '\\' || p[2] == '/');
}

} // namespace

bool IsStagedId(const std::string& s) { return IsLowerHex(s, kStagedIdBytes * 2); }

bool IsSha256Hex(const std::string& s) { return IsLowerHex(s, 64); }

std::string StagedIdFromBytes(const unsigned char* bytes, std::size_t n) {
    if (bytes == nullptr || n != kStagedIdBytes) {
        return std::string();
    }
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(kHex[(bytes[i] >> 4) & 0x0f]);
        out.push_back(kHex[bytes[i] & 0x0f]);
    }
    return out;
}

SourcePathVerdict ClassifySourcePath(const std::string& p, bool windowsRules) {
    if (p.empty()) {
        return SourcePathVerdict::Empty;
    }
    if (p.find('\0') != std::string::npos) {
        return SourcePathVerdict::EmbeddedNul;
    }
    if (!windowsRules) {
        return p[0] == '/' ? SourcePathVerdict::Ok : SourcePathVerdict::NotAbsolute;
    }
    if (p.size() >= 2 && IsSlash(p[0], true) && IsSlash(p[1], true)) {
        if (p.size() >= 3 && (p[2] == '?' || p[2] == '.')) {
            return SourcePathVerdict::DeviceNamespace;
        }
        // \\server\share\... — needs a server and a share name.
        const std::size_t serverEnd = p.find_first_of("\\/", 2);
        if (serverEnd == std::string::npos || serverEnd == 2 || serverEnd + 1 >= p.size()) {
            return SourcePathVerdict::NotAbsolute;
        }
        return SourcePathVerdict::Unc;
    }
    // "\??\" is the NT object-manager prefix; refuse it with the device namespaces.
    if (p.size() >= 4 && IsSlash(p[0], true) && p[1] == '?' && p[2] == '?' && IsSlash(p[3], true)) {
        return SourcePathVerdict::DeviceNamespace;
    }
    return IsDriveAbsolute(p) ? SourcePathVerdict::Ok : SourcePathVerdict::NotAbsolute;
}

bool IsRefusedReparseTag(std::uint32_t tag) { return (tag & 0x20000000u) != 0; }

const char* StageOriginName(StageOrigin origin) {
    switch (origin) {
    case StageOrigin::Picker:
        return "picker";
    case StageOrigin::Drop:
        return "drop";
    case StageOrigin::Paste:
        return "paste";
    case StageOrigin::Create:
        return "create";
    case StageOrigin::Other:
        break;
    }
    return "other";
}

std::string StagedDataFileName(const std::string& sanitizedName) {
    std::string lower = sanitizedName;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; });
    const std::string meta = kMetaFileName;
    if (lower.compare(0, meta.size(), meta) != 0) {
        return sanitizedName;
    }
    // Sanitized again: the prefix must not push a name already at the length cap past it.
    return smatchet::attachments::SanitizeFileName("_" + sanitizedName);
}

std::string SerializeStagedMeta(const StagedMeta& meta) {
    try {
        nlohmann::json j{{"id", meta.Id},         {"fileName", meta.FileName}, {"size", meta.SizeBytes},
                         {"sha256", meta.Sha256}, {"origin", meta.Origin},     {"created", meta.CreatedAtSec}};
        if (!meta.Owner.empty()) {
            j["owner"] = meta.Owner;
        }
        return j.dump();
    } catch (const std::exception&) { // catch-all-ok: dump throws only on invalid UTF-8; "" = cannot serialize
        return std::string();
    }
}

bool ParseStagedMeta(const std::string& json, StagedMeta& out) {
    out = StagedMeta{};
    std::string err;
    const nlohmann::json j = smatchet::json_safe::ParseBounded(json, err, 64u * 1024u);
    // SMATCHET_DEVIATION(rule=duplication; reason=the staged.json field checks mirror the attachment cache's entry.json reader by shape only, and the two stores must not share a codec; owner=att-core; revisit=never)
    if (!err.empty() || !j.is_object()) {
        return false;
    }
    const auto id = j.find("id");
    const auto name = j.find("fileName");
    const auto size = j.find("size");
    const auto sha = j.find("sha256");
    // SMATCHET_DEVIATION(rule=duplication; reason=the staged.json field checks mirror the attachment cache's entry.json reader by shape only, and the two stores must not share a codec; owner=att-core; revisit=never)
    if (id == j.end() || !id->is_string() || name == j.end() || !name->is_string() || size == j.end() ||
        !size->is_number_unsigned() || sha == j.end() || !sha->is_string()) {
        return false;
    }
    StagedMeta m;
    m.Id = id->get<std::string>();
    m.FileName = name->get<std::string>();
    m.SizeBytes = size->get<std::uint64_t>();
    m.Sha256 = sha->get<std::string>();
    if (!IsStagedId(m.Id) || m.FileName.empty() || smatchet::attachments::SanitizeFileName(m.FileName) != m.FileName ||
        StagedDataFileName(m.FileName) != m.FileName || !IsSha256Hex(m.Sha256)) {
        return false;
    }
    const auto origin = j.find("origin");
    if (origin != j.end() && origin->is_string()) {
        m.Origin = origin->get<std::string>();
    }
    const auto owner = j.find("owner");
    if (owner != j.end() && owner->is_string()) {
        m.Owner = owner->get<std::string>();
    }
    const auto created = j.find("created");
    if (created == j.end() || !created->is_number_integer()) {
        return false;
    }
    if (!created->is_number_unsigned() && created->get<std::int64_t>() < 0) {
        return false;
    }
    if (created->is_number_unsigned() &&
        created->get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        return false;
    }
    m.CreatedAtSec = created->get<std::int64_t>();
    out = std::move(m);
    return true;
}

std::vector<std::string> SelectOrphans(const std::vector<StagedEntryInfo>& entries,
                                       const std::set<std::string>& referencedIds, std::int64_t nowSec,
                                       std::int64_t graceSec) {
    // Bounded so the grace and slack arithmetic below cannot overflow.
    constexpr std::int64_t kBound = std::numeric_limits<std::int64_t>::max() / 4;
    nowSec = std::max<std::int64_t>(-kBound, std::min<std::int64_t>(nowSec, kBound));
    graceSec = std::max<std::int64_t>(0, std::min<std::int64_t>(graceSec, kBound));
    std::vector<std::string> out;
    for (const auto& e : entries) {
        if (!IsStagedId(e.Id) || e.OtherOwner || referencedIds.count(e.Id) != 0) {
            continue;
        }
        // A creation time more than a day ahead of the clock was tampered with or skewed: without this it
        // would never expire.
        if (e.CreatedAtSec <= nowSec - graceSec || e.CreatedAtSec > nowSec + kFutureCreatedSlackSec) {
            out.push_back(e.Id);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool FitsStore(std::uint64_t used, std::uint64_t add, std::uint64_t cap) { return used <= cap && add <= cap - used; }

std::vector<std::string> SelectEvictionsForSpace(const std::vector<StagedEntryInfo>& entries,
                                                 const std::set<std::string>& referencedIds,
                                                 std::int64_t sessionStartSec, std::uint64_t bytesNeeded,
                                                 std::uint64_t capBytes) {
    std::uint64_t used = 0;
    std::vector<const StagedEntryInfo*> candidates;
    for (const auto& e : entries) {
        used = (std::numeric_limits<std::uint64_t>::max() - used < e.SizeBytes)
                   ? std::numeric_limits<std::uint64_t>::max()
                   : used + e.SizeBytes;
        if (IsStagedId(e.Id) && !e.OtherOwner && referencedIds.count(e.Id) == 0 && e.CreatedAtSec < sessionStartSec) {
            candidates.push_back(&e);
        }
    }
    if (FitsStore(used, bytesNeeded, capBytes)) {
        return std::vector<std::string>();
    }
    std::sort(candidates.begin(), candidates.end(), [](const StagedEntryInfo* a, const StagedEntryInfo* b) {
        return a->CreatedAtSec != b->CreatedAtSec ? a->CreatedAtSec < b->CreatedAtSec : a->Id < b->Id;
    });
    std::vector<std::string> out;
    for (const StagedEntryInfo* e : candidates) {
        out.push_back(e->Id);
        used = used >= e->SizeBytes ? used - e->SizeBytes : 0;
        if (FitsStore(used, bytesNeeded, capBytes)) {
            return out;
        }
    }
    return std::vector<std::string>();
}

std::string PastedImageFileName(std::int64_t epochSec) {
    // SMATCHET_DEVIATION(rule=duplication; reason=the gmtime_s / gmtime_r portability shim is three lines; sharing it with the GitHub client would couple the staging store to Tracker code; owner=att-core; revisit=never)
    std::time_t t = static_cast<std::time_t>(epochSec < 0 ? 0 : epochSec);
    std::tm tmUtc{};
#if defined(_WIN32)
    gmtime_s(&tmUtc, &t);
#else
    gmtime_r(&t, &tmUtc);
#endif
    char buf[64];
    std::snprintf(buf, sizeof(buf), "pasted-image-%04d%02d%02d-%02d%02d%02d.png", tmUtc.tm_year + 1900,
                  tmUtc.tm_mon + 1, tmUtc.tm_mday, tmUtc.tm_hour, tmUtc.tm_min, tmUtc.tm_sec);
    return std::string(buf);
}

} // namespace staging
} // namespace smatchet
