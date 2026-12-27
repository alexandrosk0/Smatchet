#include "TrackerLabelListPure.h"

#include "StringUtil.h"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace smatchet {
namespace labels {

namespace {

void AppendLabelName(const nlohmann::json& node, CommaNames commaNames, std::vector<std::string>& out) {
    if (!node.is_string()) {
        return;
    }
    std::string name = TrimCopy(node.get<std::string>());
    // A labels value is stored comma-separated, so a name with a comma would come back as two labels.
    if (!name.empty() && name.size() <= kMaxLabelBytes &&
        (commaNames == CommaNames::Keep || name.find(',') == std::string::npos)) {
        out.push_back(std::move(name));
    }
}

} // namespace

TrackerError ReadJiraLabelPage(const nlohmann::json& page, std::vector<std::string>& out, bool& last) {
    const auto values = page.is_object() ? page.find("values") : page.end();
    if (values == page.end() || !values->is_array()) {
        return TrackerErrorParse("The Jira label list has no values array.");
    }
    for (const nlohmann::json& node : *values) {
        AppendLabelName(node, CommaNames::Skip, out);
    }
    const auto isLast = page.find("isLast");
    last = values->empty() || (isLast != page.end() && isLast->is_boolean() && isLast->get<bool>());
    return TrackerError();
}

TrackerError ReadGitHubLabelPage(const nlohmann::json& page, std::size_t perPage, std::vector<std::string>& out,
                                 bool& last, CommaNames commaNames) {
    if (!page.is_array()) {
        return TrackerErrorParse("The GitHub label list is not a JSON array.");
    }
    for (const nlohmann::json& row : page) {
        const auto name = row.is_object() ? row.find("name") : row.end();
        if (name != row.end()) {
            AppendLabelName(*name, commaNames, out);
        }
    }
    last = page.size() < perPage;
    return TrackerError();
}

} // namespace labels
} // namespace smatchet
