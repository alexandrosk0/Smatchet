#include "AiErrorRedact.h"

#include "Utf8RepairPure.h"

#include <cctype>
#include <cstring>
#include <utility>

namespace {

// Case-insensitive ASCII substring search. Returns the index of the first match at
// or after `from`, or std::string::npos. Used for credential prefixes / header names
// a proxy may echo with arbitrary casing (issue #1286 — the `sk-` / `x-api-key`
// sweeps must not be defeated by an upper-cased reflection).
std::size_t FindCaseInsensitive(const std::string& hay, const char* needle, std::size_t from) {
    const std::size_t nl = std::strlen(needle);
    if (nl == 0) {
        return from <= hay.size() ? from : std::string::npos;
    }
    if (hay.size() < nl) {
        return std::string::npos;
    }
    for (std::size_t i = from; i + nl <= hay.size(); ++i) {
        std::size_t k = 0;
        for (; k < nl; ++k) {
            if (std::tolower(static_cast<unsigned char>(hay[i + k])) !=
                std::tolower(static_cast<unsigned char>(needle[k]))) {
                break;
            }
        }
        if (k == nl) {
            return i;
        }
    }
    return std::string::npos;
}

// One HTTP auth-scheme credential pass: "<scheme> <token>" up to the next whitespace /
// quote / comma / brace. The scheme word is preserved so a redacted line still reads
// "<scheme> [REDACTED]"; only the credential is replaced. Covers a reflected
// `Authorization: Bearer …` / `Authorization: Basic …` header echo whether the body is a
// raw header line or a JSON string value. The scheme is matched case-INsensitively (issue
// #1286): a proxy may echo "basic <b64>" lowercased, and a Basic credential has none of the
// `sk-` / prefix shapes the later sweeps could otherwise rescue.
void RedactAuthScheme(std::string& s, const char* scheme) {
    const std::string needle = std::string(scheme) + " ";
    size_t i = 0;
    while ((i = FindCaseInsensitive(s, needle.c_str(), i)) != std::string::npos) {
        const size_t valStart = i + needle.size();
        size_t valEnd = valStart;
        while (valEnd < s.size() && !std::isspace(static_cast<unsigned char>(s[valEnd])) && s[valEnd] != '"' &&
               s[valEnd] != ',' && s[valEnd] != '}') {
            ++valEnd;
        }
        if (valEnd > valStart) {
            s.replace(valStart, valEnd - valStart, "[REDACTED]");
            i = valStart + 10;
        } else {
            i = valStart;
        }
    }
}

// Bearer + Basic. Basic is handled explicitly (issue #1286) because a base64 Basic-auth
// credential carries none of the `sk-` / Bearer shapes the other sweeps key on.
void RedactAuthSchemes(std::string& s) {
    RedactAuthScheme(s, "Bearer");
    RedactAuthScheme(s, "Basic");
}

// One JSON-style "<field>":"<value>" pass — conservative, single-level only, any case of the name.
void RedactJsonField(std::string& s, const char* field) {
    size_t i = 0;
    const std::string needle = std::string("\"") + field + "\"";
    while ((i = FindCaseInsensitive(s, needle.c_str(), i)) != std::string::npos) {
        size_t j = i + needle.size();
        while (j < s.size() && (s[j] == ' ' || s[j] == ':' || s[j] == '\t'))
            ++j;
        if (j < s.size() && s[j] == '"') {
            const size_t valStart = j + 1;
            size_t valEnd = valStart;
            while (valEnd < s.size() && s[valEnd] != '"') {
                if (s[valEnd] == '\\' && valEnd + 1 < s.size())
                    ++valEnd;
                ++valEnd;
            }
            if (valEnd > valStart) {
                s.replace(valStart, valEnd - valStart, "[REDACTED]");
                i = valStart + 10;
                continue;
            }
        }
        i += needle.size();
    }
}

// Every copy of `secret` itself. Too short a one would match ordinary words.
void RedactLiteral(std::string& s, const std::string& secret) {
    if (secret.size() < 8) {
        return;
    }
    std::size_t i = 0;
    while ((i = s.find(secret, i)) != std::string::npos) {
        s.replace(i, secret.size(), "[REDACTED]");
        i += 10;
    }
}

void RedactJsonSecretFields(std::string& s) {
    RedactJsonField(s, "api_key");
    RedactJsonField(s, "apiKey");
    RedactJsonField(s, "Authorization");
    RedactJsonField(s, "x-api-key");
    RedactJsonField(s, "anthropic-api-key");
    // GitHub PAT — Bundle B SH3. Cover both the snake_case config-field name and the
    // camelCase variant some error bodies echo. The header form ("X-GitHub-...") never
    // carries the token verbatim; the value is what matters and the `gh*_` prefix sweep
    // below catches the literal token shape regardless of surrounding key.
    RedactJsonField(s, "github_pat");
    RedactJsonField(s, "githubPat");
}

// Common id prefixes (matched case-insensitively — a proxy/upstream may echo the token
// with its prefix upper-cased; the original casing is left in place so the redacted form
// still reads e.g. "SK-[REDACTED]"):
//   OpenAI:  sk-..., sk_..., org-..., proj_..., asst_...
//   GitHub:  ghp_..., gho_..., ghs_..., ghu_..., ghr_... (PAT / OAuth / server /
//           user-to-server / refresh tokens — Bundle B SH3). github_pat_ also handled
//           here as a longer literal.
//   Linear:  lin_api_..., lin_oauth_...   Plane: plane_api_...
void RedactIdPrefixes(std::string& s) {
    static const char* kIdPrefixes[] = {"sk-",  "sk_",  "org-", "proj_",       "asst_",    "ghp_",       "gho_",
                                        "ghs_", "ghu_", "ghr_", "github_pat_", "lin_api_", "lin_oauth_", "plane_api_"};
    for (const char* prefix : kIdPrefixes) {
        size_t i = 0;
        const size_t pl = std::strlen(prefix);
        while ((i = FindCaseInsensitive(s, prefix, i)) != std::string::npos) {
            const size_t valStart = i + pl;
            size_t valEnd = valStart;
            while (valEnd < s.size() &&
                   (std::isalnum(static_cast<unsigned char>(s[valEnd])) || s[valEnd] == '-' || s[valEnd] == '_')) {
                ++valEnd;
            }
            if (valEnd - valStart >= 8) {
                s.replace(valStart, valEnd - valStart, "[REDACTED]");
                i = valStart + 10;
            } else {
                i = valEnd;
            }
        }
    }
}

// Raw (unquoted) API-key header-line echoes: "x-api-key: <key>", "anthropic-api-key:
// <key>", "api-key: <key>" (case-insensitive header name). The JSON field scrubber only
// catches the quoted "field":"value" form, and the id-prefix sweep only catches keys with
// a known shape (sk-…). This redacts the value REGARDLESS of prefix, so a provider key
// rotation can't reopen the leak (issue #1286). We match the header name followed directly
// by optional space + ':' (the quoted form has a '"' there, so it is not redacted twice)
// and replace the value token up to the next whitespace. A single "api-key" pass covers
// x-api-key / anthropic-api-key too, since both end in it.
void RedactApiKeyHeaderLines(std::string& s) {
    const char* kApiKeyHeader = "api-key";
    const std::size_t hl = std::strlen(kApiKeyHeader);
    std::size_t i = 0;
    while ((i = FindCaseInsensitive(s, kApiKeyHeader, i)) != std::string::npos) {
        std::size_t k = i + hl;
        while (k < s.size() && (s[k] == ' ' || s[k] == '\t')) {
            ++k;
        }
        if (k >= s.size() || s[k] != ':') {
            i += hl; // not a header line ("api-key" not followed by ':'); skip past it
            continue;
        }
        ++k; // past ':'
        while (k < s.size() && (s[k] == ' ' || s[k] == '\t')) {
            ++k;
        }
        const std::size_t valStart = k;
        std::size_t valEnd = valStart;
        while (valEnd < s.size() && !std::isspace(static_cast<unsigned char>(s[valEnd])) && s[valEnd] != '"' &&
               s[valEnd] != ',' && s[valEnd] != '}') {
            ++valEnd;
        }
        if (valEnd > valStart) {
            s.replace(valStart, valEnd - valStart, "[REDACTED]");
            i = valStart + 10;
        } else {
            i = valStart; // empty value; valStart is past the colon so this advances
        }
    }
}

} // namespace

namespace smatchet {
namespace ai {
namespace pure {

// Ordered passes — auth-scheme first (establishes the "Bearer [REDACTED]" shape that the
// later header-line pass must not clobber), then JSON fields, id prefixes, raw api-key
// header lines, then the length cap. See each helper for the trust-boundary rationale.
std::string RedactProviderErrorBody(const std::string& body, const std::string& secret) {
    std::string s(body, 0, kMaxRedactInputBytes);
    if (body.size() > kMaxRedactInputBytes) {
        const std::size_t end = s.find_last_of(" \t\r\n,{");
        s.resize(end == std::string::npos ? 0 : end);
        if (s.empty()) {
            s = "[one unbroken text, not shown]";
        }
    }
    RedactLiteral(s, secret);
    std::string escaped; // some servers write '/' as "\\/" in JSON
    for (const char c : secret) {
        if (c == '/') {
            escaped.push_back('\\');
        }
        escaped.push_back(c);
    }
    RedactLiteral(s, escaped);
    RedactAuthSchemes(s);
    RedactJsonSecretFields(s);
    RedactIdPrefixes(s);
    RedactApiKeyHeaderLines(s);
    if (s.size() > kMaxProviderErrorBodyChars) {
        s.resize(kMaxProviderErrorBodyChars);
        smatchet::utf8::TrimPartialTail(s);
        s.append("…");
    }
    // The text also goes into JSON command results, which refuse invalid UTF-8.
    return smatchet::utf8::ReplaceInvalid(std::move(s));
}

} // namespace pure
} // namespace ai
} // namespace smatchet
