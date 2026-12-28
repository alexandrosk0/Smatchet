#ifndef SMATCHET_TESTS_TRACKER_REQUEST_RECORDER_H
#define SMATCHET_TESTS_TRACKER_REQUEST_RECORDER_H

// Records what a tracker client sends to the loopback fixture as contract-snapshot entries (release gate R6).
// One request becomes one line: method, decoded path, sorted decoded query, the headers the backend chose, and
// the body. Nothing that differs between runs or machines is written (port, User-Agent, lengths, multipart
// boundary), and no credential: a header whose name says it carries one is reduced to its scheme. A JSON body
// is written in canonical form with its values, because the driver's inputs are constants; a date-time keeps
// its format and loses its digits, because a request that carries "now" would otherwise differ on every run.

#include "ContractSnapshot.h"

#include "Json/BoundedJsonParse.h"
#include "StringUtil.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace smatchet_tests {
namespace contract {

const std::size_t kMaxRecordedBodyBytes = 4u * 1024u * 1024u;

/// Headers the HTTP stack adds for every request, whatever the backend asked for.
inline bool IsTransportHeader(const std::string& lowerName) {
    static const char* const kNames[] = {"host",        "user-agent",        "accept-encoding", "content-length",
                                         "connection",  "transfer-encoding", "expect",          "remote_addr",
                                         "remote_port", "local_addr",        "local_port"};
    for (const char* name : kNames) {
        if (lowerName == name) {
            return true;
        }
    }
    return false;
}

inline bool HeaderCarriesCredential(const std::string& lowerName) {
    // Jira's CSRF opt-out for uploads: a fixed word, not a secret, and part of the request's contract.
    if (lowerName == "x-atlassian-token") {
        return false;
    }
    static const char* const kMarkers[] = {"auth", "token", "key", "secret", "cookie", "password"};
    for (const char* marker : kMarkers) {
        if (lowerName.find(marker) != std::string::npos) {
            return true;
        }
    }
    return false;
}

/// `Basic abc` keeps its scheme, a bare key keeps nothing.
inline std::string RedactCredential(const std::string& value) {
    const std::size_t space = value.find(' ');
    if (space == std::string::npos || space == 0) {
        return "<redacted>";
    }
    return value.substr(0, space) + " <redacted>";
}

/// A multipart content type without the boundary curl invents per request.
inline std::string StableHeaderValue(const std::string& lowerName, const std::string& value) {
    if (lowerName == "content-type") {
        const std::size_t boundary = value.find("boundary=");
        if (boundary != std::string::npos) {
            return value.substr(0, boundary) + "boundary=<boundary>";
        }
    }
    return value;
}

inline std::string RenderHeaders(const httplib::Headers& headers) {
    std::set<std::string> rendered;
    for (const auto& header : headers) {
        const std::string name = ToLowerAsciiCopy(header.first);
        if (IsTransportHeader(name)) {
            continue;
        }
        const std::string value =
            HeaderCarriesCredential(name) ? RedactCredential(header.second) : StableHeaderValue(name, header.second);
        rendered.insert(name + ": " + value);
    }
    std::string joined;
    for (const std::string& one : rendered) {
        joined += joined.empty() ? one : "; " + one;
    }
    return joined;
}

/// The query string of the request line, decoded, keys sorted. Read from the target and not from the parsed
/// parameters, because the server also folds a form-encoded body into those.
inline std::string RenderQuery(const std::string& target) {
    const std::size_t mark = target.find('?');
    if (mark == std::string::npos) {
        return std::string();
    }
    std::vector<std::string> pairs;
    std::size_t begin = mark + 1;
    while (begin <= target.size()) {
        std::size_t end = target.find('&', begin);
        if (end == std::string::npos) {
            end = target.size();
        }
        if (end > begin) {
            const std::string pair = target.substr(begin, end - begin);
            const std::size_t equals = pair.find('=');
            const std::string key = httplib::decode_query_component(pair.substr(0, equals));
            const std::string value =
                equals == std::string::npos ? std::string() : httplib::decode_query_component(pair.substr(equals + 1));
            pairs.push_back(key + "=" + value);
        }
        begin = end + 1;
    }
    std::sort(pairs.begin(), pairs.end());
    std::string joined;
    for (const std::string& pair : pairs) {
        joined += joined.empty() ? pair : "&" + pair;
    }
    return joined;
}

/// Runs of whitespace become one space, so a reflowed GraphQL document is the same document.
inline std::string CollapseWhitespace(const std::string& text) {
    std::string collapsed;
    bool pendingSpace = false;
    for (const char c : text) {
        if (std::isspace(static_cast<unsigned char>(c)) != 0) {
            pendingSpace = !collapsed.empty();
            continue;
        }
        if (pendingSpace) {
            collapsed.push_back(' ');
            pendingSpace = false;
        }
        collapsed.push_back(c);
    }
    return collapsed;
}

inline bool IsDigitAt(const std::string& text, std::size_t at) {
    return at < text.size() && text[at] >= '0' && text[at] <= '9';
}

/// True when an ISO-8601 date and time (`2026-01-15T09:00:00`) starts at `at`.
inline bool IsIsoDateTimeAt(const std::string& text, std::size_t at) {
    static const char* const kPattern = "dddd-dd-ddTdd:dd:dd";
    for (std::size_t i = 0; kPattern[i] != '\0'; ++i) {
        const bool matches =
            kPattern[i] == 'd' ? IsDigitAt(text, at + i) : (at + i < text.size() && text[at + i] == kPattern[i]);
        if (!matches) {
            return false;
        }
    }
    return true;
}

/// A request that carries "now" (a changed-since window) would differ on every run. Each date-time keeps its
/// format, which the server parses, and loses its digits: `<time dddd-dd-ddTdd:dd:dd.dddZ>`.
inline std::string ScrubTimestamps(const std::string& text) {
    std::string scrubbed;
    std::size_t i = 0;
    while (i < text.size()) {
        if (!IsIsoDateTimeAt(text, i)) {
            scrubbed.push_back(text[i++]);
            continue;
        }
        const std::size_t start = i;
        i += 19;
        if (i < text.size() && text[i] == '.') {
            for (++i; IsDigitAt(text, i); ++i) {
            }
        }
        if (i < text.size() && text[i] == 'Z') {
            ++i;
        } else if (i < text.size() && (text[i] == '+' || text[i] == '-') && IsDigitAt(text, i + 1)) {
            for (++i; IsDigitAt(text, i) || (i < text.size() && text[i] == ':'); ++i) {
            }
        }
        scrubbed += "<time ";
        for (std::size_t k = start; k < i; ++k) {
            scrubbed.push_back(IsDigitAt(text, k) ? 'd' : text[k]);
        }
        scrubbed.push_back('>');
    }
    return scrubbed;
}

/// The parts of a multipart body, sorted: a field by name, a file by name, filename and content type. The bytes
/// of a part are not recorded.
inline std::string RenderMultipart(const httplib::Request& request) {
    std::multiset<std::string> parts;
    for (const auto& field : request.form.fields) {
        parts.insert("field:" + field.first);
    }
    for (const auto& file : request.form.files) {
        parts.insert("file:" + file.first + "[filename=" + file.second.filename + ",type=" + file.second.content_type +
                     "]");
    }
    std::string joined;
    for (const std::string& part : parts) {
        joined += joined.empty() ? part : "," + part;
    }
    return "multipart(" + joined + ")";
}

/// The body as the server parsed it: JSON in its canonical form (keys sorted), with a GraphQL document's
/// whitespace collapsed. The driver's inputs are constants, so the values are part of the contract.
inline std::string RenderBody(const httplib::Request& request) {
    if (request.is_multipart_form_data()) {
        return RenderMultipart(request);
    }
    if (request.body.empty()) {
        return "none";
    }
    std::string error;
    nlohmann::json body = smatchet::json_safe::ParseBounded(request.body, error, kMaxRecordedBodyBytes);
    if (!error.empty()) {
        return "not-json(" + std::to_string(request.body.size()) + " bytes)";
    }
    if (body.is_object() && body.contains("query") && body["query"].is_string()) {
        body["query"] = CollapseWhitespace(body["query"].get<std::string>());
    }
    return body.dump();
}

/// The loopback authority differs per run; a request that echoes it (a `next` link, a redirect target) is
/// written with a fixed name instead.
inline std::string ScrubLoopbackAuthority(std::string text, int port) {
    const std::string authority = "127.0.0.1:" + std::to_string(port);
    for (std::size_t at = text.find(authority); at != std::string::npos; at = text.find(authority, at)) {
        text.replace(at, authority.size(), "<fixture>");
    }
    return text;
}

inline std::string RenderRequest(const httplib::Request& request, int port) {
    std::string line = request.method + " " + request.path;
    const std::string query = RenderQuery(request.target);
    if (!query.empty()) {
        line += " ?" + query;
    }
    line += " | headers: " + RenderHeaders(request.headers) + " | body: " + RenderBody(request);
    for (char& c : line) {
        if (c == '\r' || c == '\n') {
            c = ' ';
        }
    }
    return ScrubTimestamps(ScrubLoopbackAuthority(std::move(line), port));
}

/// Collects rendered requests under the operation that is running. The fixture calls Observe on its server
/// thread; the test thread names the operation before each call and reads the entries after the last one.
class TrackerRequestRecorder {
  public:
    explicit TrackerRequestRecorder(int port) : port_(port) {}

    void BeginOperation(const std::string& name) {
        std::lock_guard<std::mutex> lock(mutex_);
        operation_ = name;
        operations_.insert(name);
    }

    void Observe(const httplib::Request& request) {
        std::string line = RenderRequest(request, port_);
        std::lock_guard<std::mutex> lock(mutex_);
        requests_.push_back(std::make_pair(operation_, std::move(line)));
    }

    /// One entry per request, `<operation> #NN`, numbered in the order the server received them: the clients
    /// send one request at a time, so the order is theirs. An operation that sent nothing gets one
    /// `sends-no-request` entry: going silent, or starting to send, is then a visible change.
    Entries TakeEntries() const {
        std::lock_guard<std::mutex> lock(mutex_);
        Entries entries;
        std::map<std::string, int> sent;
        for (const auto& request : requests_) {
            const int index = ++sent[request.first];
            const std::string number = (index < 10 ? "0" : "") + std::to_string(index);
            entries[request.first + " #" + number] = request.second;
        }
        for (const std::string& operation : operations_) {
            if (sent.count(operation) == 0) {
                entries[operation + " #00"] = "sends-no-request";
            }
        }
        return entries;
    }

    std::size_t RequestCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return requests_.size();
    }

  private:
    const int port_;
    mutable std::mutex mutex_;
    std::string operation_;
    std::set<std::string> operations_;
    std::vector<std::pair<std::string, std::string>> requests_;
};

} // namespace contract
} // namespace smatchet_tests

#endif // SMATCHET_TESTS_TRACKER_REQUEST_RECORDER_H
