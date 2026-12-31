// What a rich text has that Markdown cannot write (underline, colors, alignment, merged cells), so the editor can say
// what a save takes away. The converters in AdfToMarkdown.cpp write the rest.

#include "MarkdownConvert_Internal.h"
#include "StringUtil.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <iterator>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using nlohmann::json;

namespace MarkdownConvert {
namespace md_detail {

namespace {

// A pipe table has header cells in its first row only.
bool HasHeaderCellBelowFirstRow(const json& table) {
    const json& rows = ContentOf(table);
    if (!rows.is_array() || rows.empty())
        return false;
    return std::any_of(std::next(rows.begin()), rows.end(), [](const json& row) {
        const json& cells = ContentOf(row);
        return cells.is_array() && std::any_of(cells.begin(), cells.end(), [](const json& cell) {
                   return StringField(cell, "type") == "tableHeader";
               });
    });
}

// Adds what Markdown cannot write of one ADF node that it does write.
void CollectLostAdfFormattingOfNode(const json& node, std::vector<std::string>& lost) {
    static const std::unordered_set<std::string> kWritten = {"strong", "em", "strike", "code", "link"};
    const std::string type = StringField(node, "type");
    const auto marks = node.find("marks");
    bool code = false;
    bool otherLink = false;
    bool unwritableLink = false;
    if (marks != node.end() && marks->is_array()) {
        for (const auto& mark : *marks) {
            const std::string name = StringField(mark, "type");
            if (!name.empty() && (type != "text" || kWritten.count(name) == 0))
                AddLostFormatting(lost, name);
            code = code || name == "code";
            if (name == "link") {
                const std::string href = StringField(AttrsOf(mark), "href");
                otherLink = otherLink || !IsWebAddress(href);
                unwritableLink = unwritableLink || (!href.empty() && MdLinkDestination(href).empty());
            }
        }
    }
    if (unwritableLink || (code && otherLink))
        AddLostFormatting(lost, "link"); // code keeps only a web link
    if (type == "table" && HasHeaderCellBelowFirstRow(node))
        AddLostFormatting(lost, "headerCells");
    if (type == "tableCell" || type == "tableHeader") {
        if (IntAttr(node, "colspan", 1) > 1 || IntAttr(node, "rowspan", 1) > 1)
            AddLostFormatting(lost, "mergedCells");
        if (!StringField(AttrsOf(node), "background").empty())
            AddLostFormatting(lost, "backgroundColor");
    }
}

// The formatting that a CSS declaration sets on a `tag` element and Markdown cannot write, or "" (also for a value that
// sets nothing, or only what the tag does by itself).
std::string LostCssFormatting(const std::string& tag, const std::string& property, const std::string& value) {
    static const std::unordered_set<std::string> kNoEffect = {"",       "inherit", "initial", "unset", "transparent",
                                                              "normal", "none",    "400",     "auto"};
    static const std::unordered_map<std::string, std::string> kNames = {
        {"color", "textColor"}, {"background", "backgroundColor"}, {"background-color", "backgroundColor"},
        {"font", "font"},       {"font-family", "font"},           {"font-size", "font"},
        {"font-style", "font"}, {"font-weight", "font"},
    };
    const bool sameAsTag = (property == "font-weight" && (tag == "strong" || tag == "b")) ||
                           (property == "font-style" && (tag == "em" || tag == "i"));
    if (sameAsTag || kNoEffect.count(value) != 0)
        return std::string();
    if (property == "text-align")
        return value == "left" || value == "start" ? std::string() : std::string("alignment");
    if (property == "text-decoration" || property == "text-decoration-line") {
        if (value.find("underline") != std::string::npos)
            return "underline";
        const bool strike = value.find("line-through") != std::string::npos && tag != "s" && tag != "del";
        return strike ? "strike" : std::string();
    }
    const auto it = kNames.find(property);
    return it != kNames.end() ? it->second : std::string();
}

} // namespace

void AddLostFormatting(std::vector<std::string>& lost, const std::string& name) {
    constexpr std::size_t kMost = 32;
    if (lost.size() < kMost && std::find(lost.begin(), lost.end(), name) == lost.end())
        lost.push_back(name);
}

void CollectLostAdfFormatting(const json& adf, std::vector<std::string>& lost) {
    std::vector<const json*> open = {&adf}; // not recursive: the nesting is the server's
    while (!open.empty()) {
        const json& node = *open.back();
        open.pop_back();
        const json* children = &node;
        if (node.is_object()) {
            CollectLostAdfFormattingOfNode(node, lost);
            children = &ContentOf(node);
        }
        if (children->is_array()) {
            for (auto it = children->rbegin(); it != children->rend(); ++it)
                open.push_back(&*it);
        }
    }
}

void CollectLostHtmlAttribute(const std::string& tag, const std::string& name, const std::string& rawValue,
                              std::vector<std::string>& lost) {
    const auto normalized = [](const std::string& s) { return ToLowerAsciiCopy(TrimCopyAsciiWhitespace(s)); };
    const auto addCss = [&lost, &tag](const std::string& property, const std::string& value) {
        const std::string formatting =
            LostCssFormatting(tag, property, TrimCopyAsciiWhitespace(value.substr(0, value.find('!')))); // !important
        if (!formatting.empty())
            AddLostFormatting(lost, formatting);
    };
    if (name == "style") {
        std::istringstream declarations(DecodeHtmlEntities(rawValue));
        std::string declaration;
        while (std::getline(declarations, declaration, ';')) {
            const std::size_t colon = declaration.find(':');
            if (colon != std::string::npos)
                addCss(normalized(declaration.substr(0, colon)), normalized(declaration.substr(colon + 1)));
        }
    } else if (name == "align") {
        addCss("text-align", normalized(rawValue));
    } else if (name == "data-text-color" || name == "data-background-color") { // Plane's editor
        if (normalized(rawValue) != "default")
            addCss(name.substr(name.find('-') + 1) == "text-color" ? "color" : "background-color",
                   normalized(rawValue));
    } else if (name == "colspan" || name == "rowspan") {
        if (HtmlNumberOr1(rawValue) > 1)
            AddLostFormatting(lost, "mergedCells");
    }
}

} // namespace md_detail
} // namespace MarkdownConvert
