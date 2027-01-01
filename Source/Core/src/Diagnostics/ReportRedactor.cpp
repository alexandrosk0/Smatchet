#include "Diagnostics/ReportRedactor.h"

#include "ConfigManager.h"
#include "StringUtil.h"
#include "TextRedaction.h"
#include "Utf8RepairPure.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>

namespace smatchet {
namespace diagnostics {

namespace {

const char* const kAddress = "<address>";
const char* const kName = "<name>";
const char* const kEmail = "<redacted-email>";
const char* const kSecret = "<redacted>";
const char* const kHome = "<home>";
const char* const kUserData = "<user-data>";

const std::size_t kMinNameBytes = 3;
const std::size_t kMinSecretBytes = 6;
const std::size_t kMinFolderBytes = 4; // "/" and "C:\" are no folder of the user
const int kMaxJsonDepth = 32;

char LowerAscii(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool IsWordChar(char c) {
    const char lower = LowerAscii(c);
    return (lower >= 'a' && lower <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
           (static_cast<unsigned char>(c) & 0x80u) != 0u;
}

bool IsSlash(char c) { return c == '/' || c == '\\'; }

// Hosts every user of the service has.
bool IsSharedHost(const std::string& lowerHost) {
    static const std::array<const char*, 12> kShared = {
        {"api.github.com", "github.com", "api.linear.app", "linear.app", "api.plane.so", "app.plane.so",
         "api.openai.com", "api.anthropic.com", "api.deepseek.com", "localhost", "127.0.0.1", "[::1]"}};
    return std::any_of(kShared.begin(), kShared.end(), [&lowerHost](const char* host) { return lowerHost == host; });
}

// Account names that say nothing about a person, and would take ordinary words out of a log.
bool IsGenericName(const std::string& lowerName) {
    static const std::string kGeneric =
        " root user users admin administrator home default public info debug warn error trace warning mail email "
        "contact "
        "support hello team dev test github jira linear plane smatchet http https www true false null atlassian issue "
        "issues ";
    return kGeneric.find(" " + lowerName + " ") != std::string::npos;
}

// The host of an address as a person writes it: with or without a scheme, a user name, a port or a path.
std::string HostOf(const std::string& url) {
    const std::size_t scheme = url.find("://");
    const std::size_t start = scheme == std::string::npos ? 0 : scheme + 3;
    std::string host = url.substr(start, url.find_first_of("/?#\\", start) - start);
    const std::size_t at = host.rfind('@');
    if (at != std::string::npos) {
        host.erase(0, at + 1);
    }
    const std::size_t afterBracket = host.find(']');
    const std::size_t port = host.find(':', afterBracket == std::string::npos ? 0 : afterBracket);
    return ToLowerAsciiCopy(TrimCopyAsciiWhitespace(host.substr(0, port)));
}

std::string FirstPathPart(const std::string& url) {
    const std::size_t scheme = url.find("://");
    const std::size_t path = url.find('/', scheme == std::string::npos ? 0 : scheme + 3);
    return path == std::string::npos ? std::string()
                                     : url.substr(path + 1, url.find_first_of("/?#", path + 1) - path - 1);
}

// The server of every web address, except those every user has, and every "something.atlassian.net". Covers servers
// that are in no setting any more.
std::string ReplaceServers(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    std::size_t done = 0;
    for (std::size_t at = text.find("://"); at != std::string::npos; at = text.find("://", at + 3)) {
        const std::size_t start = at + 3;
        const std::size_t end = (std::min)(text.find_first_of("/?#\\ \t\r\n\"'(),;|", start), text.size());
        if (end == start || start < done || at == 0 || !IsWordChar(text[at - 1])) {
            continue;
        }
        // Not ended by a '<': an earlier pass may have put "<name>" or "<redacted>" into it. "<https://host>" keeps its
        // '>'.
        std::size_t stop = end;
        if (text[end - 1] == '>' && std::count(text.data() + start, text.data() + end, '<') == 0) {
            --stop;
        }
        const std::string server = text.substr(start, stop - start);
        if (server.find('@') == std::string::npos && IsSharedHost(HostOf(server))) {
            continue;
        }
        out.append(text, done, start - done);
        out += kAddress;
        done = stop;
    }
    return out.append(text, done, std::string::npos);
}

std::string ReplaceCloudSites(const std::string& text) {
    const std::string cloud = ".atlassian.net";
    const std::string lower = ToLowerAsciiCopy(text);
    std::string out;
    out.reserve(text.size());
    std::size_t done = 0;
    for (std::size_t at = lower.find(cloud); at != std::string::npos; at = lower.find(cloud, at + cloud.size())) {
        std::size_t start = at;
        while (start > done && (IsWordChar(text[start - 1]) || text[start - 1] == '-')) {
            --start;
        }
        if (start == at) {
            continue;
        }
        out.append(text, done, start - done);
        out += kAddress;
        done = at + cloud.size();
    }
    return out.append(text, done, std::string::npos);
}

// "%2Facme" and, in JSON, "\\nacme": the letters before the name belong to the encoding.
bool IsEncodedCharBefore(const std::string& text, std::size_t pos) {
    const auto isHex = [](char c) { return (c >= '0' && c <= '9') || (LowerAscii(c) >= 'a' && LowerAscii(c) <= 'f'); };
    if (pos >= 3 && text[pos - 3] == '%' && isHex(text[pos - 2]) && isHex(text[pos - 1])) {
        return true;
    }
    return pos >= 2 && text[pos - 2] == '\\' && (text[pos - 1] == 'n' || text[pos - 1] == 'r' || text[pos - 1] == 't');
}

std::string WithSlashes(std::string path, const char* slash) {
    std::string out;
    out.reserve(path.size() + 16);
    for (const char c : path) {
        if (IsSlash(c)) {
            out += slash;
        } else {
            out += c;
        }
    }
    return out;
}

// Length of "/home/", "/Users/" or "C:\Users\" at `pos` when a path starts there, else 0. A "/users/" in the middle of
// a web address is not one.
std::size_t UserFolderPrefix(const std::string& text, std::size_t pos) {
    const bool drive = pos + 2 < text.size() && text[pos + 1] == ':' && IsSlash(text[pos + 2]) &&
                       (pos == 0 || !IsWordChar(text[pos - 1]));
    if (drive) {
        std::size_t at = pos + 2;
        while (at < text.size() && IsSlash(text[at])) {
            ++at;
        }
        if (at + 5 < text.size() && ToLowerAsciiCopy(text.substr(at, 5)) == "users" && IsSlash(text[at + 5])) {
            at += 6;
            while (at < text.size() && IsSlash(text[at])) {
                ++at;
            }
            return at - pos;
        }
        return 0;
    }
    if (text[pos] != '/' || (pos > 0 && (IsWordChar(text[pos - 1]) || text[pos - 1] == '.' || text[pos - 1] == '-' ||
                                         text[pos - 1] == ':' || text[pos - 1] == ']'))) {
        return 0;
    }
    if (text.compare(pos, 6, "/home/") == 0) {
        return 6;
    }
    return text.compare(pos, 7, "/Users/") == 0 ? 7 : 0;
}

// The account name in a path that none of the known folders covered: another account, or the same folder spelled in
// another way.
std::string ReplaceUserFolders(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        const std::size_t prefix = UserFolderPrefix(text, i);
        if (prefix == 0) {
            out += text[i++];
            continue;
        }
        const bool spacesAllowed = text[i] != '/';
        out.append(text, i, prefix);
        i += prefix;
        const std::size_t end = (std::min)(
            text.find_first_of(spacesAllowed ? "/\\\r\n\"'<>|:*?" : "/\\\r\n\"'<>|:*? \t),;", i), text.size());
        if (end > i) {
            out += kName;
        }
        i = end;
    }
    return out;
}

} // namespace

ReportRedactor::ReportRedactor(const TrackerConfig& cfg, const std::string& userDataDir, const std::string& homeDir) {
    AddFolder(userDataDir, kUserData);
    AddFolder(homeDir, kHome);
    const std::size_t homeEnd = homeDir.find_last_not_of("/\\");
    if (homeEnd != std::string::npos) {
        const std::string home = homeDir.substr(0, homeEnd + 1);
        AddName(home.substr(home.find_last_of("/\\") + 1)); // npos + 1 is 0: the whole text
    }
    AddSettings(cfg);
}

void ReportRedactor::AddSettings(const TrackerConfig& cfg) {
    for (const std::string& url :
         {cfg.Domain, cfg.ActiveJiraDomain, cfg.PlaneUrl, cfg.GitHubBaseUrl, cfg.LinearBaseUrl, cfg.LinearWorkspaceUrl,
          cfg.BugReportGitHubBaseUrl, cfg.AiOllamaBaseUrl, cfg.AiBaseUrl, cfg.AiDeepSeekBaseUrl}) {
        AddAddress(url);
    }
    AddEmail(cfg.Email);
    for (const JiraBackendInstance& site : cfg.JiraBackends) {
        AddAddress(site.Domain);
        AddEmail(site.Email);
    }
    AddName(cfg.PlaneWorkspaceSlug);
    AddName(cfg.GitHubOwner);
    AddName(cfg.GitHubRepo);
    std::size_t pos = 0;
    while (pos < cfg.GitCommitRepos.size()) { // "owner/repo, owner/repo"
        const std::size_t end = (std::min)(cfg.GitCommitRepos.find_first_of("/,; ", pos), cfg.GitCommitRepos.size());
        AddName(cfg.GitCommitRepos.substr(pos, end - pos));
        pos = end + 1;
    }
    AddName(FirstPathPart(cfg.LinearWorkspaceUrl));
    for (const smatchet::linear_account::LinearAccount& account : cfg.LinearAccounts) {
        AddName(account.WorkspaceName);
        AddName(account.WorkspaceUrlName);
    }
    for (const std::string& secret :
         {cfg.ApiToken, cfg.PlaneApiKey, cfg.GitHubPat, cfg.LinearApiKey, cfg.BugReportGitHubPat, cfg.BugReportRelayKey,
          cfg.McpAuthToken, cfg.AiApiKey, cfg.AiAnthropicApiKey, cfg.AiDeepSeekApiKey}) {
        AddSecret(secret);
    }
#if defined(SMATCHET_WITH_WHISPER)
    AddSecret(cfg.WhisperApiKey);
#endif
    for (const JiraBackendInstance& site : cfg.JiraBackends) {
        AddSecret(site.ApiToken);
    }
    std::stable_sort(literals_.begin(), literals_.end(),
                     [](const Literal& a, const Literal& b) { return a.Lower.size() > b.Lower.size(); });
}

void ReportRedactor::Add(const std::string& value, const char* with, Edges whole) {
    if (!value.empty()) {
        literals_.push_back(Literal{ToLowerAsciiCopy(value), with, whole});
    }
}

void ReportRedactor::AddSecret(const std::string& secret) {
    if (secret.size() >= kMinSecretBytes) {
        Add(secret, kSecret, Edges::None);
    }
}

void ReportRedactor::AddName(const std::string& name) {
    const std::string trimmed = TrimCopyAsciiWhitespace(name);
    if (trimmed.size() >= kMinNameBytes && !IsGenericName(ToLowerAsciiCopy(trimmed))) {
        Add(trimmed, kName, Edges::Both);
    }
}

void ReportRedactor::AddAddress(const std::string& url) {
    const std::string host = HostOf(url);
    if (host.size() < kMinNameBytes || IsSharedHost(host) || IsGenericName(host)) {
        return;
    }
    Add(host, kAddress, host.find('.') == std::string::npos ? Edges::Both : Edges::None);
    const std::string cloud = ".atlassian.net"; // its first part is the name of the company
    if (host.size() > cloud.size() && EndsWithAscii(host, cloud)) {
        AddName(host.substr(0, host.size() - cloud.size()));
    }
}

void ReportRedactor::AddEmail(const std::string& email) {
    const std::string trimmed = TrimCopyAsciiWhitespace(email);
    const std::size_t at = trimmed.find('@');
    if (at == std::string::npos) {
        AddName(trimmed);
        return;
    }
    Add(trimmed, kEmail, Edges::None);
    Add(trimmed.substr(0, at) + "%40" + trimmed.substr(at + 1), kEmail, Edges::None); // in a web address
    AddName(trimmed.substr(0, at));
}

void ReportRedactor::AddFolder(const std::string& path, const char* with) {
    const std::size_t end = path.find_last_not_of("/\\");
    if (end == std::string::npos || end + 1 < kMinFolderBytes) {
        return;
    }
    const std::string folder = path.substr(0, end + 1);
    for (const char* slash : {"/", "\\", "\\\\"}) { // the last one as it stands in JSON
        Add(WithSlashes(folder, slash), with, Edges::After);
    }
}

const ReportRedactor::Literal* ReportRedactor::MatchAt(const std::string& text, std::size_t pos) const {
    const auto found = std::find_if(literals_.begin(), literals_.end(), [&text, pos](const Literal& literal) {
        const std::size_t size = literal.Lower.size();
        if (size > text.size() - pos ||
            !std::equal(literal.Lower.begin(), literal.Lower.end(), text.begin() + static_cast<std::ptrdiff_t>(pos),
                        [](char lower, char c) { return lower == LowerAscii(c); })) {
            return false;
        }
        const bool wordBefore = pos > 0 && IsWordChar(text[pos - 1]) && !IsEncodedCharBefore(text, pos);
        const bool wordAfter = pos + size < text.size() && IsWordChar(text[pos + size]);
        return literal.Whole == Edges::None || (!wordAfter && (literal.Whole == Edges::After || !wordBefore));
    });
    return found == literals_.end() ? nullptr : &*found;
}

std::string ReportRedactor::ReplaceLiterals(const std::string& text) const {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        const Literal* const literal = MatchAt(text, i);
        if (literal == nullptr) {
            out += text[i++];
            continue;
        }
        out += literal->With;
        i += literal->Lower.size();
    }
    return out;
}

std::string ReportRedactor::Redact(const std::string& text) const {
    // By shape first: a name replaced inside "jane@acme.com" would leave something that is no address any more. And
    // last, for what the folders and names next to it hid.
    const std::string byShape = privacy::RedactLogText(utf8::ReplaceInvalid(text));
    return privacy::RedactLogText(ReplaceCloudSites(ReplaceServers(ReplaceUserFolders(ReplaceLiterals(byShape)))));
}

nlohmann::json ReportRedactor::RedactJsonText(const nlohmann::json& value) const {
    return RedactNested(value, kMaxJsonDepth);
}

nlohmann::json ReportRedactor::RedactNested(const nlohmann::json& value, int depthLeft) const {
    if (value.is_string()) {
        return Redact(value.get_ref<const std::string&>());
    }
    if (!value.is_structured()) {
        return value;
    }
    if (depthLeft == 0) {
        return "<redacted>";
    }
    if (value.is_array()) {
        nlohmann::json out = nlohmann::json::array();
        for (const nlohmann::json& item : value) {
            out.push_back(RedactNested(item, depthLeft - 1));
        }
        return out;
    }
    nlohmann::json out = nlohmann::json::object();
    for (auto it = value.begin(); it != value.end(); ++it) {
        out[Redact(it.key())] = RedactNested(it.value(), depthLeft - 1);
    }
    return out;
}

} // namespace diagnostics
} // namespace smatchet
