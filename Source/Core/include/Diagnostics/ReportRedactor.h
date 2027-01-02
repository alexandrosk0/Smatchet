#ifndef SMATCHET_DIAGNOSTICS_REPORT_REDACTOR_H
#define SMATCHET_DIAGNOSTICS_REPORT_REDACTOR_H

#include <cstddef>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

struct TrackerConfig;

// Takes the user's own addresses, names and folders out of what Smatchet adds to a problem report. Pure.

namespace smatchet {
namespace diagnostics {

/// Built once for a report. Takes out what the settings name (server addresses, workspace, account and repository
/// names, e-mail addresses, keys), the home and user data folders, and what its shape gives away: tokens, e-mail
/// addresses, the server of any web address, another account's folder. A help, not a guarantee: a name that is in no
/// setting stays. So do addresses every user has (api.github.com, ...). `homeDir` and `userDataDir` may be empty.
class ReportRedactor {
  public:
    ReportRedactor(const TrackerConfig& cfg, const std::string& userDataDir, const std::string& homeDir);

    /// Also take out what `cfg` names: settings that are saved but not in use yet.
    void AddSettings(const TrackerConfig& cfg);

    /// The result is valid UTF-8 whatever `text` is.
    std::string Redact(const std::string& text) const;

    /// Redact for every string and every key of `value`. Objects nested too deep are replaced as a whole.
    nlohmann::json RedactJsonText(const nlohmann::json& value) const;

  private:
    /// Which neighbours may not be part of a longer word.
    enum class Edges : unsigned char { None, After, Both };
    struct Literal {
        std::string Lower; // compared without regard to ASCII case
        std::string With;
        Edges Whole;
    };

    void Add(const std::string& value, const char* with, Edges whole);
    void AddSecret(const std::string& secret);
    void AddName(const std::string& name);
    void AddAddress(const std::string& url);
    void AddEmail(const std::string& email);
    void AddFolder(const std::string& path, const char* with);
    nlohmann::json RedactNested(const nlohmann::json& value, int depthLeft) const;
    const Literal* MatchAt(const std::string& text, std::size_t pos) const;
    std::string ReplaceLiterals(const std::string& text) const;

    std::vector<Literal> literals_; // longest first
};

} // namespace diagnostics
} // namespace smatchet

#endif // SMATCHET_DIAGNOSTICS_REPORT_REDACTOR_H
