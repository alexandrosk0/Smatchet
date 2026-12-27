#include "LinearQueryFromJql.h"

#include "LinearClientHelpers.h"
#include "StringUtil.h"

#include <cctype>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace linear {

namespace {

std::string ToLower(const std::string& s) {
    std::string out = s;
    for (std::string::size_type i = 0; i < out.size(); ++i) {
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(out[i])));
    }
    return out;
}

std::string StripQuotes(const std::string& s) {
    if (s.size() >= 2 && (s.front() == '"' || s.front() == '\'') && s.back() == s.front()) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

void AddWarning(JqlToLinearResult& r, const std::string& w) {
    if (!r.Warning.empty()) {
        r.Warning += "; ";
    }
    r.Warning += w;
}

// Find the first occurrence of `needle` in `hay` at index >= `from` that lies
// OUTSIDE any quoted span. Quote spans open on `'`/`"` and close on the matching
// quote (no escape handling — mirrors StripQuotes). Quote state is tracked from
// the start of `hay` so a `from` past a balanced split point is safe. Returns
// npos when no top-level match exists. This keeps connector/operator substrings
// that live inside quoted values (e.g. `"work in progress"`) from being treated
// as structural tokens.
std::string::size_type FindTopLevel(const std::string& hay, const std::string& needle,
                                    std::string::size_type from = 0) {
    if (needle.empty() || needle.size() > hay.size()) {
        return std::string::npos;
    }
    char quote = 0;
    for (std::string::size_type i = 0; i < hay.size(); ++i) {
        const char c = hay[i];
        if (quote != 0) {
            if (c == quote) {
                quote = 0;
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
            continue;
        }
        if (i >= from && i + needle.size() <= hay.size() && hay.compare(i, needle.size(), needle) == 0) {
            return i;
        }
    }
    return std::string::npos;
}

// Split on a whitespace-delimited, case-insensitive `AND` connector. Quote-aware:
// an ` and ` inside a quoted value (e.g. `summary ~ "cut and paste"`) is treated
// atomically and does not split the clause.
void SplitTopLevelAnd(const std::string& s, std::vector<std::string>& out) {
    const std::string lower = ToLower(s);
    const std::string token = " and ";
    std::string::size_type start = 0;
    std::string::size_type pos = FindTopLevel(lower, token, start);
    while (pos != std::string::npos) {
        out.push_back(s.substr(start, pos - start));
        start = pos + token.size();
        pos = FindTopLevel(lower, token, start);
    }
    out.push_back(s.substr(start));
}

// ANDs one more condition on `key` into the filter. Linear ANDs the keys of an IssueFilter, so a key that is already
// taken (`labels = bug AND labels = ui`) goes into the filter's `and` list instead of replacing the first condition.
void AddCondition(JqlToLinearResult& r, const char* key, nlohmann::json condition) {
    if (!r.Filter.contains(key)) {
        r.Filter[key] = std::move(condition);
        return;
    }
    nlohmann::json repeated = nlohmann::json::object();
    repeated[key] = std::move(condition);
    r.Filter["and"].push_back(std::move(repeated));
}

// Splits the text after IN into its items. The list ends at its own closing bracket, and `outRest` receives what
// follows it. Brackets and commas inside a quoted item belong to the item; a quote elsewhere (`won't-fix`) is text.
// `outClosed` is false when the list or a quoted item in it never ends.
std::vector<std::string> ParseInList(const std::string& raw, std::string& outRest, bool& outClosed) {
    std::vector<std::string> items;
    std::string inner = TrimCopyIsspace(raw);
    const bool bracketed = !inner.empty() && inner.front() == '(';
    if (bracketed) {
        inner.erase(inner.begin());
    }
    outClosed = !bracketed;
    char quote = '\0';
    std::string::size_type start = 0;
    for (std::string::size_type i = 0; i <= inner.size(); ++i) {
        const char c = i < inner.size() ? inner[i] : ')';
        if (i < inner.size() && quote != 0) {
            if (c == quote) {
                quote = '\0';
            }
            continue;
        }
        if ((c == '"' || c == '\'') && TrimCopyIsspace(inner.substr(start, i - start)).empty()) {
            quote = c;
        } else if (c == ',' || c == ')') {
            std::string item = StripQuotes(TrimCopyIsspace(inner.substr(start, i - start)));
            if (!item.empty()) {
                items.push_back(std::move(item));
            }
            start = i + 1;
            if (c == ')') {
                outClosed = quote == 0 && (outClosed || i < inner.size());
                outRest = i < inner.size() ? TrimCopyIsspace(inner.substr(start)) : std::string();
                break;
            }
        }
    }
    return items;
}

bool PriorityNameToInt(const std::string& nameLower, int& out) {
    if (nameLower == "urgent") {
        out = 1;
    } else if (nameLower == "high") {
        out = 2;
    } else if (nameLower == "medium") {
        out = 3;
    } else if (nameLower == "low") {
        out = 4;
    } else if (nameLower == "no priority" || nameLower == "none" || nameLower == "no_priority") {
        out = 0;
    } else {
        return false;
    }
    return true;
}

enum ClauseOp { kEq, kNeq, kIn, kNotIn, kContains };

// Detect the operator in a clause and split it into field + raw value. Returns
// false when no recognized operator is present.
bool DetectOperator(const std::string& clause, const std::string& lower, ClauseOp& op, std::string& field,
                    std::string& valueRaw) {
    // All operator scans are quote-aware (FindTopLevel) so an operator substring
    // inside a quoted value (e.g. the ` in ` of `summary ~ "x in y"`, or the `=`
    // of `text ~ "a = b"`) is never mistaken for the clause operator — which
    // previously corrupted the split and silently dropped the text search.
    std::string::size_type p;
    if ((p = FindTopLevel(lower, " not in ")) != std::string::npos) {
        op = kNotIn;
        field = clause.substr(0, p);
        valueRaw = clause.substr(p + 8);
    } else if ((p = FindTopLevel(lower, " in ")) != std::string::npos) {
        op = kIn;
        field = clause.substr(0, p);
        valueRaw = clause.substr(p + 4);
    } else if ((p = FindTopLevel(clause, "!=")) != std::string::npos) {
        op = kNeq;
        field = clause.substr(0, p);
        valueRaw = clause.substr(p + 2);
    } else if ((p = FindTopLevel(clause, "~")) != std::string::npos) {
        op = kContains;
        field = clause.substr(0, p);
        valueRaw = clause.substr(p + 1);
    } else if ((p = FindTopLevel(clause, "=")) != std::string::npos) {
        op = kEq;
        field = clause.substr(0, p);
        valueRaw = clause.substr(p + 1);
    } else {
        return false;
    }
    return true;
}

// One clause, split and lowered once. `Items` is filled for IN and NOT IN only.
struct Clause {
    ClauseOp Op = kEq;
    std::string Field; // lower case
    std::string Value;
    std::string ValueLower;
    std::vector<std::string> Items;
};

void HandleUser(const Clause& c, const char* relation, JqlToLinearResult& r) {
    nlohmann::json condition;
    if (c.Op == kEq && c.ValueLower == "currentuser()") {
        condition["isMe"]["eq"] = true;
    } else if (c.Op == kEq) {
        // Rows and lists show the display name; a full name may be typed.
        nlohmann::json either = nlohmann::json::array({nlohmann::json::object(), nlohmann::json::object()});
        either[0]["name"]["containsIgnoreCase"] = c.Value;
        either[1]["displayName"]["containsIgnoreCase"] = c.Value;
        condition["or"] = std::move(either);
    } else {
        AddWarning(r, std::string("unsupported ") + relation + " operator");
        return;
    }
    AddCondition(r, relation, std::move(condition));
}

void HandleStatus(const Clause& c, JqlToLinearResult& r) {
    nlohmann::json condition;
    if (c.Op == kEq) {
        condition["name"]["eq"] = c.Value;
    } else if (c.Op == kNeq) {
        condition["name"]["neq"] = c.Value;
    } else if (c.Op == kIn) {
        condition["name"]["in"] = c.Items;
    } else {
        AddWarning(r, "unsupported status operator");
        return;
    }
    AddCondition(r, "state", std::move(condition));
}

void HandleLabels(const Clause& c, JqlToLinearResult& r) {
    nlohmann::json condition;
    if (c.Op == kEq) {
        condition["name"]["eq"] = c.Value;
    } else if (c.Op == kIn) {
        condition["name"]["in"] = c.Items;
    } else {
        AddWarning(r, "unsupported labels operator");
        return;
    }
    AddCondition(r, "labels", std::move(condition));
}

void HandlePriority(const Clause& c, JqlToLinearResult& r) {
    if (c.Op != kEq && c.Op != kIn) {
        AddWarning(r, "unsupported priority operator");
        return;
    }
    const std::vector<std::string> names = c.Op == kIn ? c.Items : std::vector<std::string>(1, c.Value);
    std::vector<int> levels;
    for (const std::string& name : names) {
        int level = 0;
        if (PriorityNameToInt(ToLower(name), level)) {
            levels.push_back(level);
        } else {
            AddWarning(r, "unknown priority '" + name + "'");
        }
    }
    if (levels.empty()) {
        return;
    }
    nlohmann::json condition;
    if (c.Op == kEq) {
        condition["eq"] = levels.front();
    } else {
        condition["in"] = levels;
    }
    AddCondition(r, "priority", std::move(condition));
}

// `project = X` and `team = X`: equality on one name or key.
void HandleNamedRelation(const Clause& c, const char* relation, const char* attribute, JqlToLinearResult& r) {
    if (c.Op != kEq) {
        AddWarning(r, std::string("unsupported ") + relation + " operator");
        return;
    }
    nlohmann::json condition;
    condition[attribute]["eq"] = c.Value;
    AddCondition(r, relation, std::move(condition));
}

// `summary ~` / `title ~` search the title, `description ~` the description, `text ~` either of them.
void HandleText(const Clause& c, JqlToLinearResult& r) {
    nlohmann::json contains;
    contains["containsIgnoreCase"] = c.Value;
    if (c.Field != "text") {
        AddCondition(r, c.Field == "description" ? "description" : "title", std::move(contains));
        return;
    }
    nlohmann::json inTitle;
    inTitle["title"] = contains;
    nlohmann::json inDescription;
    inDescription["description"] = std::move(contains);
    nlohmann::json either = nlohmann::json::array();
    either.push_back(std::move(inTitle));
    either.push_back(std::move(inDescription));
    AddCondition(r, "or", std::move(either));
}

// The team key the filter already asks for; empty when none.
std::string FilterTeamKey(const JqlToLinearResult& r) {
    return r.HasFilter() && r.Filter.contains("team") ? r.Filter["team"]["key"]["eq"].get<std::string>()
                                                      : std::string();
}

void WarnTeamIgnored(const std::string& team, JqlToLinearResult& r) {
    AddWarning(r, "team '" + team + "' ignored: the issue key names its own team");
}

// key = "ENG-42" → the team and the number, which together name one issue. That team also replaces the configured
// scope (BuildIssueFilter), so the clause finds an issue of another team.
void HandleKey(const Clause& c, JqlToLinearResult& r) {
    ParsedLinearIssueKey parsed;
    if (c.Op != kEq) {
        AddWarning(r, "unsupported key operator");
    } else if (!ParseLinearIssueKey(c.Value, parsed)) {
        AddWarning(r, "key value '" + c.Value + "' is not a Linear issue key");
    } else if (r.HasFilter() && r.Filter.contains("number")) {
        AddWarning(r, "only one key clause is supported ('" + c.Value + "' dropped)");
    } else {
        const std::string team = FilterTeamKey(r);
        if (!team.empty() && !EqualsIgnoreCaseAscii(team, parsed.TeamKey)) {
            WarnTeamIgnored(team, r);
        }
        r.Filter["team"]["key"]["eq"] = ToUpperAsciiCopy(parsed.TeamKey);
        r.Filter["number"]["eq"] = parsed.Number;
    }
}

void HandleTeam(const Clause& c, JqlToLinearResult& r) {
    if (c.Op == kEq && r.HasFilter() && r.Filter.contains("number")) { // a key clause came first
        if (!EqualsIgnoreCaseAscii(c.Value, FilterTeamKey(r))) {
            WarnTeamIgnored(c.Value, r);
        }
    } else {
        HandleNamedRelation(c, "team", "key", r);
    }
}

bool IsTextField(const std::string& field) {
    return field == "text" || field == "summary" || field == "title" || field == "description";
}

// Map one already-split clause into the result filter. Operator detection +
// per-field dispatch are kept thin (the heavy lifting lives in the Handle*
// helpers) so this stays under the size/branch caps.
void ProcessClause(const std::string& clauseRaw, JqlToLinearResult& r) {
    const std::string clause = TrimCopyIsspace(clauseRaw);
    if (clause.empty()) {
        return;
    }
    const std::string lower = ToLower(clause);

    Clause c;
    std::string field;
    std::string valueRaw;
    if (!DetectOperator(clause, lower, c.Op, field, valueRaw)) {
        AddWarning(r, "unsupported clause '" + clause + "'");
        return;
    }
    c.Field = ToLower(TrimCopyIsspace(field));
    c.Value = StripQuotes(TrimCopyIsspace(valueRaw));
    c.ValueLower = ToLower(c.Value);

    // Reject an OR buried inside a single clause rather than guess its meaning.
    // Quote-aware (scan the full clause, not the stripped value) so an ` or `
    // inside a quoted text value (e.g. `summary ~ "cats or dogs"`) is treated
    // atomically and the text search survives instead of being dropped. For a list
    // only the text after its closing bracket counts.
    std::string afterList;
    bool listClosed = true;
    bool hasOr = false;
    if (c.Op == kIn || c.Op == kNotIn) {
        c.Items = ParseInList(valueRaw, afterList, listClosed);
        hasOr = FindTopLevel(" " + ToLower(afterList) + " ", " or ") != std::string::npos;
    } else {
        hasOr = FindTopLevel(lower, " or ") != std::string::npos;
    }
    if (hasOr) {
        AddWarning(r, "OR is not supported (clause '" + clause + "' dropped)");
        return;
    }
    if (!listClosed) {
        AddWarning(r, "the list in '" + clause + "' has no end");
    }
    if (!afterList.empty()) {
        AddWarning(r, "ignored '" + afterList + "' after the list");
    }

    if (c.Field == "assignee") {
        HandleUser(c, "assignee", r);
    } else if (c.Field == "reporter" || c.Field == "creator") {
        HandleUser(c, "creator", r);
    } else if (c.Field == "status" || c.Field == "state") {
        HandleStatus(c, r);
    } else if (c.Field == "labels" || c.Field == "label") {
        HandleLabels(c, r);
    } else if (c.Field == "priority") {
        HandlePriority(c, r);
    } else if (c.Field == "project") {
        HandleNamedRelation(c, "project", "name", r);
    } else if (c.Field == "team") {
        HandleTeam(c, r);
    } else if (c.Field == "key" || c.Field == "issuekey") {
        HandleKey(c, r);
    } else if (c.Op == kContains && IsTextField(c.Field)) {
        HandleText(c, r);
    } else {
        AddWarning(r, "unsupported field '" + c.Field + "'");
    }
}

} // namespace

JqlToLinearResult TranslateJqlToLinearFilter(const std::string& jql) {
    JqlToLinearResult r;
    r.Ok = true;

    std::string s = TrimCopyIsspace(jql);
    if (s.empty()) {
        return r;
    }

    // Strip a trailing ORDER BY (Linear ordering is set elsewhere). Quote-aware so an
    // " order by " inside a quoted value (e.g. text ~ "work order by priority") is not
    // mistaken for the structural clause and truncated mid-value.
    const std::string lower = ToLower(s);
    const std::string::size_type ob = FindTopLevel(lower, " order by ");
    if (ob != std::string::npos) {
        AddWarning(r, "ORDER BY ignored");
        s = TrimCopyIsspace(s.substr(0, ob));
    }

    std::vector<std::string> clauses;
    SplitTopLevelAnd(s, clauses);
    for (std::string::size_type i = 0; i < clauses.size(); ++i) {
        ProcessClause(clauses[i], r);
    }
    return r;
}

} // namespace linear
} // namespace smatchet
