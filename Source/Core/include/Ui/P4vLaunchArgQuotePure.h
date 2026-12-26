#ifndef SMATCHET_P4V_LAUNCH_ARG_QUOTE_PURE_H
#define SMATCHET_P4V_LAUNCH_ARG_QUOTE_PURE_H

// Pure C++14, header-only, no platform headers. Builds the p4vc command line: a custom
// command template is filled in by BuildCustomCommand, and QuoteWinArg quotes a single
// argv element so it round-trips through Windows' CommandLineToArgvW parser
// (the rule set ShellExecuteW / CreateProcessW apply to the lpParameters /
// command-line buffer). Header-only + std::wstring->std::wstring so the
// doctest rig can exercise the trailing-backslash + embedded-quote corner
// cases without a Windows toolchain or a spawned process.
// Implements the canonical Microsoft argument-quoting algorithm
// ("Everyone quotes command line arguments the wrong way", Daniel Colascione):
//   * A run of N backslashes followed by a literal '"' must emit 2N+1
//     backslashes then \" so the parser reads N literal backslashes + a
//     literal quote.
//   * A run of N backslashes immediately before the CLOSING wrap quote must
//     emit 2N backslashes — otherwise the parser pairs them with the wrap
//     and the argument boundary shifts (the trailing-backslash injection bug).
//   * Backslashes not adjacent to a quote pass through unchanged.

#include "ExecutableSearchPure.h"
#include "P4ArgumentPure.h"
#include "StringUtil.h"
#include "Tracker/TrackerHttpPure.h" // UrlEncode

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace P4vLaunch {

/// The algorithm above, over UTF-16 (`std::wstring`) or UTF-8 (`std::string`): every character it looks at is ASCII.
template <typename Char> std::basic_string<Char> QuoteWinArg(const std::basic_string<Char>& arg) {
    using String = std::basic_string<Char>;
    const Char quote = static_cast<Char>('"');
    const Char backslash = static_cast<Char>('\\');
    // CPP_CODE_AUDIT.md #33 (empty argument dropped): an empty `arg` also has no
    // whitespace/quote, so it used to take the bare-token fast path below and return
    // "" (zero characters) — CommandLineToArgvW needs the literal two-character `""`
    // to preserve an empty argument as its own argv slot; returning nothing makes the
    // argument vanish when the caller joins args with spaces, silently shifting every
    // argument after it. Must be checked before the bare-token fast path.
    if (arg.empty()) {
        return String(2, quote);
    }
    // Bare token: paste verbatim. The program may be a batch file; for any other the quotes change nothing. (A trailing
    // backslash here is harmless because there is no wrap quote to collide
    // with — CommandLineToArgvW treats unquoted backslashes literally.)
    if (smatchet::executable_search::IsBareBatchArgument(arg)) {
        return arg;
    }
    String out;
    out.reserve(arg.size() + 4);
    out.push_back(quote);
    size_t bsRun = 0; // consecutive backslashes pending emission
    for (size_t i = 0; i < arg.size(); ++i) {
        const Char c = arg[i];
        if (c == backslash) {
            ++bsRun;
            continue;
        }
        if (c == quote) {
            // Double every preceding backslash, then escape the quote.
            out.append(bsRun * 2 + 1, backslash);
            out.push_back(quote);
            bsRun = 0;
            continue;
        }
        if (bsRun != 0) {
            out.append(bsRun, backslash);
            bsRun = 0;
        }
        out.push_back(c);
    }
    // Backslashes immediately before the closing wrap quote must be doubled.
    out.append(bsRun * 2, backslash);
    out.push_back(quote);
    return out;
}

inline std::wstring QuoteWinArgWidePure(const std::wstring& arg) { return QuoteWinArg(arg); }

/// #1712 — a {file} / {cl} value no custom command can carry safely, whether or not the template quotes the
/// placeholder. A double quote closes the template's wrap quote and can add arguments; a trailing backslash
/// escapes that closing quote (`"foo\"`) and swallows the template tokens after it. A line break ends the command,
/// and cmd.exe splits arguments at some of the other control characters.
/// Returns true when the value must be rejected.
inline bool P4vCustomCommandFieldRejected(const std::string& value) {
    return value.find('"') != std::string::npos || (!value.empty() && value.back() == '\\') ||
           (!value.empty() && !smatchet::p4arg::IsSafeP4Argument(value));
}

using smatchet::executable_search::HasCmdMetaCharacter;
using smatchet::executable_search::MayRunThroughCmd;

namespace detail {

/// True when `program`, a path or a name as a command line gives it, is a shell or an interpreter: one that may read
/// its arguments as code of its own.
inline bool IsShellName(const std::string& program) {
    std::string name = ToLowerAsciiCopy(program.substr(program.find_last_of("\\/:") + 1)); // npos + 1 is 0
    name.resize((std::min)(name.find('.'), name.size()));
    name.resize(name.find_last_not_of("0123456789") + 1); // python311
    static const std::string kShells =
        " cmd powershell powershell_ise pwsh pwsh-preview bash git-bash git-cmd sh dash ksh csh tcsh zsh "
        "fish nu busybox wsl wt ssh plink wscript cscript mshta py pyw python pythonw perl ruby php lua luajit tclsh "
        "node deno bun ";
    return !name.empty() && kShells.find(" " + name + " ") != std::string::npos;
}

/// True when every character of `value` is without a meaning of its own in any shell, and the value has no option in
/// it that would stand alone once a shell has split the line.
inline bool IsPlainShellText(const std::string& value) {
    if (value.find(" -") != std::string::npos || value.find(" /") != std::string::npos) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](char c) {
        const bool alphanumeric = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        return alphanumeric || std::string(" _-./\\:@#+~").find(c) != std::string::npos;
    });
}

/// The words of a command template, for finding the programs it names wherever they stand
/// (`conhost.exe cmd.exe /c ...`, `git-bash.exe -c "p4 ..."`).
inline std::vector<std::string> TemplateWords(const std::string& commandTemplate) {
    static const char kSeparators[] = " \t\"'`=,;&|()<>";
    std::vector<std::string> words;
    std::size_t begin = commandTemplate.find_first_not_of(kSeparators);
    while (begin != std::string::npos) {
        const std::size_t end = commandTemplate.find_first_of(kSeparators, begin);
        words.push_back(commandTemplate.substr(begin, end == std::string::npos ? end : end - begin));
        begin = commandTemplate.find_first_not_of(kSeparators, end); // npos stays npos
    }
    return words;
}

} // namespace detail

/// True for a value that must not be handed to `exe`, which would read part of it as a command. A batch file is run
/// by cmd.exe. A shell reads the whole line as its own language, so only characters without a meaning in one are let
/// through; `commandTemplate` ("" for none) names it when another program starts it. The same goes for a template
/// with `""` in it, since programs differ in what that does to the quotes around a value, and for a batch file to one
/// with an escaped quote (`\"`, `^"`), which cmd.exe counts differently from the program behind it.
inline bool WouldRunAsCommand(const std::string& exe, const std::string& value,
                              const std::string& commandTemplate = std::string()) {
    const std::vector<std::string> words = detail::TemplateWords(commandTemplate);
    if (detail::IsShellName(exe) || std::any_of(words.begin(), words.end(), detail::IsShellName) ||
        commandTemplate.find("\"\"") != std::string::npos) {
        return !detail::IsPlainShellText(value);
    }
    if (!MayRunThroughCmd(exe) && std::none_of(words.begin(), words.end(), smatchet::executable_search::IsBatchFile)) {
        return false;
    }
    // An empty placeholder can bring a backslash and a quote together.
    const bool escapes = commandTemplate.find('^') != std::string::npos ||
                         commandTemplate.find("\\\"") != std::string::npos ||
                         commandTemplate.find("\\{") != std::string::npos;
    return HasCmdMetaCharacter(value) || (escapes && !detail::IsPlainShellText(value));
}

/// WouldRunAsCommand for the values `commandTemplate` uses: one that has no placeholder there is never passed on.
inline bool TemplateWouldRunValue(const std::string& exe, const std::string& commandTemplate, const std::string& file,
                                  const std::string& cl) {
    const auto runs = [&](const char* placeholder, const std::string& value) {
        return commandTemplate.find(placeholder) != std::string::npos && WouldRunAsCommand(exe, value, commandTemplate);
    };
    return runs("{file}", file) || runs("{cl}", cl);
}

/// A custom command split into the program and its argument line, with the placeholders filled in.
struct CustomCommand {
    enum class Status {
        Ok,
        UnsafeValue, ///< a {file} / {cl} value that would break the command line
        LineBreak,   ///< the template has a line break in it
        NoProgram    ///< the template does not start with a program of its own
    };
    Status Result = Status::NoProgram;
    std::string Exe;
    std::string Args;
    std::string Url; ///< set instead of Exe / Args for an `https://...` template: the address to open
};

namespace detail {

/// `args` with {file}, {line} and {cl} filled in. A value stays one argument, spaces included: inside quotes the
/// template wrote it goes in as it is, anywhere else it is quoted here (#3215). An empty value adds nothing.
inline std::string FillPlaceholders(const std::string& args, const std::string& file, const std::string& line,
                                    const std::string& cl) {
    std::string out;
    out.reserve(args.size() + file.size() + line.size() + cl.size() + 4);
    bool inQuotes = false;
    std::size_t backslashes = 0; // the run right before position i, which decides what a quote after it means
    // What `out` ends with, when that is a closing quote. Two quoted runs that touch would put `""` between them,
    // which CommandLineToArgvW reads as a quote character: a value next to one is joined to it instead.
    enum class Closed { No, ByTemplate, ByValue };
    Closed closed = Closed::No;
    std::size_t joinedAt = std::string::npos; // where a run was reopened, while only backslashes came after it
    const auto reopen = [&out, &joinedAt]() {
        out.pop_back();
        const std::size_t text = out.find_last_not_of('\\');    // npos + 1 is 0
        out.resize(out.size() - (out.size() - (text + 1)) / 2); // no longer in front of a quote: no longer doubled
        joinedAt = out.size();
    };
    for (std::size_t i = 0; i < args.size();) {
        const std::string* value = nullptr;
        std::size_t keySize = 0;
        if (args.compare(i, 6, "{file}") == 0) {
            value = &file;
            keySize = 6;
        } else if (args.compare(i, 6, "{line}") == 0) {
            value = &line;
            keySize = 6;
        } else if (args.compare(i, 4, "{cl}") == 0) {
            value = &cl;
            keySize = 4;
        }
        if (value == nullptr) {
            const char c = args[i++];
            const bool delimiter = c == '"' && backslashes % 2 == 0;
            backslashes = c == '\\' ? backslashes + 1 : 0;
            if (delimiter) {
                inQuotes = !inQuotes;
                if (inQuotes && closed == Closed::ByValue) {
                    reopen();
                    closed = Closed::No;
                    continue;
                }
            }
            closed = delimiter && !inQuotes ? Closed::ByTemplate : Closed::No;
            if (joinedAt != std::string::npos && c != '\\') {
                if (c == '"') { // the backslashes before the join are in front of a quote again
                    const std::size_t text = out.substr(0, joinedAt).find_last_not_of('\\') + 1; // npos + 1 is 0
                    out.insert(joinedAt, joinedAt - text, '\\');
                }
                joinedAt = std::string::npos;
            }
            out.push_back(c);
            continue;
        }
        i += keySize;
        if (value->empty()) {
            // Nothing stands between the quoted runs on either side of it, so they are joined as well.
            closed = closed == Closed::ByTemplate ? Closed::ByValue : closed;
            continue;
        }
        const std::string quoted = inQuotes ? *value : QuoteWinArg(*value);
        const bool addsQuotes = !inQuotes && quoted.front() == '"';
        if (addsQuotes && closed != Closed::No) {
            reopen();
            out.append(quoted, 1, std::string::npos);
        } else {
            if (addsQuotes) {
                out.append(backslashes, '\\'); // doubled, so they stay backslashes and do not escape this quote
            }
            out += quoted;
        }
        closed = addsQuotes ? Closed::ByValue : Closed::No;
        joinedAt = std::string::npos;
        backslashes = 0; // no value ends in a backslash (P4vCustomCommandFieldRejected)
    }
    return out;
}

/// True for `http://` / `https://` and a server name that are the template's own text: a value never picks the server.
inline bool IsWebTemplate(const std::string& text) {
    const std::size_t scheme = text.compare(0, 8, "https://") == 0 ? 8u : text.compare(0, 7, "http://") == 0 ? 7u : 0u;
    const std::size_t serverEnd = scheme == 0u ? std::string::npos : text.find_first_of("/?#", scheme);
    return serverEnd != std::string::npos && serverEnd > scheme &&
           text.substr(0, serverEnd).find_first_of("{}@\\") == std::string::npos;
}

/// `address` with the placeholders filled in, each value percent-encoded except for its '/'.
inline std::string FillWebAddress(const std::string& address, const std::string& file, const std::string& line,
                                  const std::string& cl) {
    std::string out;
    for (std::size_t i = 0; i < address.size();) {
        const std::string* value = nullptr;
        std::size_t keySize = 6;
        if (address.compare(i, 6, "{file}") == 0) {
            value = &file;
        } else if (address.compare(i, 6, "{line}") == 0) {
            value = &line;
        } else if (address.compare(i, 4, "{cl}") == 0) {
            value = &cl;
            keySize = 4;
        }
        if (value == nullptr) {
            out.push_back(address[i++]);
            continue;
        }
        i += keySize;
        for (const char c : *value) {
            out += c == '/' ? std::string(1, c) : UrlEncode(std::string(1, c));
        }
    }
    return out;
}

} // namespace detail

/// Fills in a custom command template: `<program> [arguments]`, the program in quotes when its path has spaces. The
/// program is the template's own text; a placeholder there is not filled in, so a tracker or Perforce value never
/// chooses what runs. A web address alone (`https://swarm/changes/{cl}`) is a command too: see CustomCommand::Url.
inline CustomCommand BuildCustomCommand(const std::string& commandTemplate, const std::string& file, int line,
                                        const std::string& cl) {
    CustomCommand out;
    const std::string command = TrimCopy(commandTemplate);
    if (command.find_first_of("\r\n") != std::string::npos) {
        out.Result = CustomCommand::Status::LineBreak;
        return out;
    }
    std::string args;
    if (!command.empty() && command[0] == '"') {
        const std::size_t end = command.find('"', 1);
        if (end != std::string::npos) {
            out.Exe = command.substr(1, end - 1);
            args = command.substr(end + 1);
        }
    } else {
        const std::size_t end = command.find_first_of(" \t");
        out.Exe = command.substr(0, end);
        args = end == std::string::npos ? std::string() : command.substr(end);
    }
    if (args.empty() && detail::IsWebTemplate(out.Exe)) {
        out.Url = detail::FillWebAddress(out.Exe, file, std::to_string(line), cl);
        out.Exe.clear();
        out.Result = CustomCommand::Status::Ok;
        return out;
    }
    if (out.Exe.empty() || out.Exe.find("{file}") != std::string::npos || out.Exe.find("{cl}") != std::string::npos) {
        out.Exe.clear();
        return out;
    }
    if (P4vCustomCommandFieldRejected(file) || P4vCustomCommandFieldRejected(cl)) {
        out.Result = CustomCommand::Status::UnsafeValue;
        return out;
    }
    out.Args = detail::FillPlaceholders(TrimCopy(args), file, std::to_string(line), cl);
    out.Result = CustomCommand::Status::Ok;
    return out;
}

} // namespace P4vLaunch

#endif // SMATCHET_P4V_LAUNCH_ARG_QUOTE_PURE_H
