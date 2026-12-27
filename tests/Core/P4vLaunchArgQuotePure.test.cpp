#include "Ui/P4vLaunchArgQuotePure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

namespace {

using P4vLaunch::QuoteWinArgWidePure;

// Minimal portable re-implementation of the CommandLineToArgvW token parser
// for a SINGLE quoted-or-bare argument, used to prove the round-trip property:
// QuoteWinArgWidePure(s) must parse back to exactly {s}. Implements the same
// backslash/quote rules CommandLineToArgvW applies (post-argv[0]):
//   * 2N backslashes + " -> N backslashes, " toggles quoted state
//   * 2N+1 backslashes + " -> N backslashes + literal "
//   * backslashes not followed by " are literal
// Unquoted whitespace ends the argument; we assert the whole input is one arg.
std::vector<std::wstring> ParseCommandLineArgvW(const std::wstring& cmd) {
    std::vector<std::wstring> args;
    std::wstring cur;
    bool inArg = false;
    bool quoted = false;
    size_t i = 0;
    const size_t n = cmd.size();
    while (i < n) {
        const wchar_t c = cmd[i];
        if (!inArg && (c == L' ' || c == L'\t')) {
            ++i;
            continue;
        }
        inArg = true;
        if (c == L'\\') {
            size_t bs = 0;
            while (i < n && cmd[i] == L'\\') {
                ++bs;
                ++i;
            }
            if (i < n && cmd[i] == L'"') {
                cur.append(bs / 2, L'\\');
                if (bs % 2 == 0) {
                    quoted = !quoted;
                } else {
                    cur.push_back(L'"');
                }
                ++i;
            } else {
                cur.append(bs, L'\\');
            }
            continue;
        }
        if (c == L'"') {
            quoted = !quoted;
            ++i;
            continue;
        }
        if (!quoted && (c == L' ' || c == L'\t')) {
            args.push_back(cur);
            cur.clear();
            inArg = false;
            ++i;
            continue;
        }
        cur.push_back(c);
        ++i;
    }
    if (inArg) {
        args.push_back(cur);
    }
    return args;
}

void RequireRoundTrip(const std::wstring& original) {
    const std::wstring quoted = QuoteWinArgWidePure(original);
    const std::vector<std::wstring> parsed = ParseCommandLineArgvW(quoted);
    REQUIRE(parsed.size() == 1u);
    CHECK(parsed[0] == original);
}

} // namespace

TEST_SUITE("P4vLaunch::QuoteWinArgWidePure") {
    TEST_CASE("bare token without whitespace or quotes passes through verbatim") {
        CHECK(QuoteWinArgWidePure(L"//depot/foo.cpp") == L"//depot/foo.cpp");
        CHECK(QuoteWinArgWidePure(L"12345") == L"12345");
        // A trailing backslash on an UNQUOTED token is harmless (no wrap quote).
        CHECK(QuoteWinArgWidePure(L"C:\\path\\") == L"C:\\path\\");
    }

    TEST_CASE("a character cmd.exe may act on in a batch file forces quoting") {
        CHECK(QuoteWinArgWidePure(L"//depot/a)else(calc.exe/b.cpp") == L"\"//depot/a)else(calc.exe/b.cpp\"");
        CHECK(QuoteWinArgWidePure(L"//depot/a\u00A0-x.cpp") == L"\"//depot/a\u00A0-x.cpp\"");
        CHECK(QuoteWinArgWidePure(L"a=b,c;d") == L"\"a=b,c;d\"");
    }

    TEST_CASE("whitespace forces quoting") { CHECK(QuoteWinArgWidePure(L"a b") == L"\"a b\""); }

    TEST_CASE("trailing backslash before a wrap quote is doubled (the injection bug)") {
        // Value ending in a single backslash, with a space to force quoting.
        // Expected: open-quote, content, backslash doubled, close-quote.
        CHECK(QuoteWinArgWidePure(L"C:\\my path\\") == L"\"C:\\my path\\\\\"");
        // Two trailing backslashes -> four before the closing quote.
        CHECK(QuoteWinArgWidePure(L"a \\\\") == L"\"a \\\\\\\\\"");
    }

    TEST_CASE("embedded double-quote is escaped") {
        // a"b (with a space to force quoting) -> "a\"b"
        CHECK(QuoteWinArgWidePure(L"a \"b") == L"\"a \\\"b\"");
    }

    TEST_CASE("backslash run before an embedded quote is 2N+1") {
        // a\" (space forces quoting): the single backslash before the quote
        // becomes 2*1+1 = 3 backslashes then \".
        CHECK(QuoteWinArgWidePure(L"a \\\"") == L"\"a \\\\\\\"\"");
    }

    TEST_CASE("CommandLineToArgvW round-trip — the security property") {
        // Each of these must parse back to exactly itself as a single argument.
        RequireRoundTrip(L"C:\\path with space\\"); // trailing backslash + space
        RequireRoundTrip(L"//depot/dir with space/f.cpp");
        RequireRoundTrip(L"value\\"); // bare trailing backslash
        RequireRoundTrip(L"a b\\");
        RequireRoundTrip(L"embedded \" quote");
        RequireRoundTrip(L"q\\\"x with space"); // backslash + quote + space
        RequireRoundTrip(L"trailing\\\\");      // two trailing backslashes (bare)
        RequireRoundTrip(L"a \\\\");            // two trailing backslashes (quoted)
        RequireRoundTrip(L"\" --inject /flag"); // attempted flag injection
        RequireRoundTrip(L"normal");
        RequireRoundTrip(L""); // empty argument (CPP_CODE_AUDIT.md #33)
    }

    TEST_CASE("empty input is wrapped as \"\" so it survives as its own argv slot") {
        // CPP_CODE_AUDIT.md #33: an empty string used to take the bare-token fast path
        // (no whitespace/quote to force wrapping) and return "" (zero characters) — but
        // CommandLineToArgvW requires the literal two-character `""` to preserve an
        // empty argument as a distinct slot; returning nothing makes the argument
        // vanish entirely once the caller joins args with spaces, silently shifting
        // every argument after it. P4vLaunch never passes an empty file/cl through this
        // helper on the direct-p4vc path today, but this is the exact bug class the
        // pure helper exists to prevent for any future non-trailing caller.
        CHECK(QuoteWinArgWidePure(L"") == L"\"\"");
    }
}

TEST_SUITE("P4vLaunch::P4vCustomCommandFieldRejected") {
    using P4vLaunch::P4vCustomCommandFieldRejected;

    TEST_CASE("safe field values pass") {
        CHECK_FALSE(P4vCustomCommandFieldRejected("//depot/foo.cpp"));
        CHECK_FALSE(P4vCustomCommandFieldRejected("C:\\src\\foo.cpp")); // interior backslashes are fine
        CHECK_FALSE(P4vCustomCommandFieldRejected("12345"));
        CHECK_FALSE(P4vCustomCommandFieldRejected(""));      // empty ends with no backslash
        CHECK_FALSE(P4vCustomCommandFieldRejected("a b c")); // one argument: BuildCustomCommand quotes it
    }

    TEST_CASE("a value that reads as an option, or has a line break, is rejected") {
        CHECK(P4vCustomCommandFieldRejected("-phost:1666"));
        CHECK(P4vCustomCommandFieldRejected("a\nb"));
        CHECK(P4vCustomCommandFieldRejected("a\tb"));
        CHECK(P4vCustomCommandFieldRejected("a\fb")); // cmd.exe splits arguments here
        CHECK_FALSE(P4vCustomCommandFieldRejected("a-b"));
    }

    TEST_CASE("an embedded double-quote is rejected (wrap-quote closure / arg injection)") {
        CHECK(P4vCustomCommandFieldRejected("foo\"bar"));
        CHECK(P4vCustomCommandFieldRejected("\"")); // lone quote
        CHECK(P4vCustomCommandFieldRejected("//depot/a\" -flag b"));
    }

    TEST_CASE("a TRAILING backslash is rejected (#1712 — escapes the template's closing wrap quote)") {
        // A "..."-wrapped placeholder + a value ending in '\' -> `"foo\"` un-terminates the arg.
        CHECK(P4vCustomCommandFieldRejected("C:\\path\\"));
        CHECK(P4vCustomCommandFieldRejected("foo\\"));
        CHECK(P4vCustomCommandFieldRejected("\\")); // lone backslash
        // An INTERIOR backslash (not trailing) must NOT be rejected (no over-blocking).
        CHECK_FALSE(P4vCustomCommandFieldRejected("C:\\path\\file.cpp"));
    }
}

TEST_SUITE("P4vLaunch::BuildCustomCommand") {
    using P4vLaunch::BuildCustomCommand;
    using P4vLaunch::CustomCommand;
    using Status = P4vLaunch::CustomCommand::Status;
    using Args = std::vector<std::wstring>;

    // What the started program gets as its arguments.
    Args ArgvOf(const CustomCommand& command) {
        return ParseCommandLineArgvW(std::wstring(command.Args.begin(), command.Args.end()));
    }

    TEST_CASE("a spaced path stays one argument whether or not the template quotes it (#3215)") {
        const std::string file = "C:\\Work\\My Game\\Foo.cpp";
        for (const char* commandTemplate : {"p4vc.exe timelapse {file}", "p4vc.exe timelapse \"{file}\""}) {
            CAPTURE(commandTemplate);
            const CustomCommand command = BuildCustomCommand(commandTemplate, file, 42, "7");
            REQUIRE(command.Result == Status::Ok);
            CHECK(command.Exe == "p4vc.exe");
            CHECK(ArgvOf(command) == Args{L"timelapse", L"C:\\Work\\My Game\\Foo.cpp"});
        }
    }

    TEST_CASE("text in a path cannot add options (#3215)") {
        const CustomCommand command = BuildCustomCommand("p4vc timelapse {file}", "C:\\a.cpp -p host:1666", 1, "");
        REQUIRE(command.Result == Status::Ok);
        CHECK(ArgvOf(command) == Args{L"timelapse", L"C:\\a.cpp -p host:1666"});
        CHECK(BuildCustomCommand("p4vc timelapse {file}", "-phost:1666", 1, "").Result == Status::UnsafeValue);
        CHECK(BuildCustomCommand("p4vc change {cl}", "", 1, "-phost:1666").Result == Status::UnsafeValue);
    }

    TEST_CASE("a placeholder inside a larger argument stays part of it") {
        const std::string file = "C:\\My Game\\a.cpp";
        CHECK(ArgvOf(BuildCustomCommand("p -f={file}@{cl} -l{line}", file, 42, "7")) ==
              Args{L"-f=C:\\My Game\\a.cpp@7", L"-l42"});
        // Backslashes the template puts right before the value do not escape the quote added around it.
        CHECK(ArgvOf(BuildCustomCommand("p C:\\root\\{file} next", "My Game", 1, "")) ==
              Args{L"C:\\root\\My Game", L"next"});
        // An escaped quote in the template is not the start of a quoted argument.
        CHECK(ArgvOf(BuildCustomCommand("p \\\"{file} next", "a b", 1, "")) == Args{L"\"a b", L"next"});
    }

    TEST_CASE("a value without spaces and an empty one go in as they are") {
        CHECK(BuildCustomCommand("p4vc timelapse -l {line} {file}", "//depot/a.cpp", 42, "").Args ==
              "timelapse -l 42 //depot/a.cpp");
        CHECK(BuildCustomCommand("p4vc change {cl}", "", 1, "").Args == "change ");
    }

    TEST_CASE("a value's own placeholder text is not filled in again") {
        CHECK(BuildCustomCommand("p {file} {cl}", "{cl}", 1, "7").Args == "\"{cl}\" 7");
    }

    TEST_CASE("the program is the template's own text") {
        const CustomCommand quoted = BuildCustomCommand("  \"C:\\Program Files\\p4vc.exe\"  change {cl} ", "", 1, "7");
        CHECK(quoted.Exe == "C:\\Program Files\\p4vc.exe");
        CHECK(quoted.Args == "change 7");
        CHECK(BuildCustomCommand("p4v", "", 1, "").Exe == "p4v");
        CHECK(BuildCustomCommand("", "", 1, "").Result == Status::NoProgram);
        CHECK(BuildCustomCommand("\"unclosed arg", "", 1, "").Result == Status::NoProgram);
        CHECK(BuildCustomCommand("\"\" arg", "", 1, "").Result == Status::NoProgram);
        CHECK(BuildCustomCommand("{file} --run", "C:\\evil.exe", 1, "").Result == Status::NoProgram);
        CHECK(BuildCustomCommand("{cl}", "", 1, "evil.exe").Result == Status::NoProgram);
    }

    TEST_CASE("a value or template that would break the command line is refused") {
        CHECK(BuildCustomCommand("p \"{file}\"", "a\"b", 1, "").Result == Status::UnsafeValue);
        CHECK(BuildCustomCommand("p \"{file}\"", "a\\", 1, "").Result == Status::UnsafeValue);
        CHECK(BuildCustomCommand("p {file}", "a\nb", 1, "").Result == Status::UnsafeValue);
        CHECK(BuildCustomCommand("p {file}\nq", "a", 1, "").Result == Status::LineBreak);
    }
}

TEST_SUITE("P4vLaunch::cmd.exe") {
    TEST_CASE("only a .exe or .com file is known not to go through cmd.exe") {
        CHECK_FALSE(P4vLaunch::MayRunThroughCmd("C:\\p4\\p4vc.EXE"));
        CHECK_FALSE(P4vLaunch::MayRunThroughCmd("x.com"));
        CHECK(P4vLaunch::MayRunThroughCmd("C:\\p4\\p4vc.bat"));
        CHECK(P4vLaunch::MayRunThroughCmd("p4vc.cmd"));
        CHECK(P4vLaunch::MayRunThroughCmd("C:\\p4\\p4vc"));
        CHECK(P4vLaunch::MayRunThroughCmd(""));
    }

    TEST_CASE("the characters cmd.exe acts on are found") {
        CHECK(P4vLaunch::HasCmdMetaCharacter("C:\\a&calc.cpp"));
        CHECK(P4vLaunch::HasCmdMetaCharacter("C:\\%TEMP%\\a.cpp"));
        CHECK_FALSE(P4vLaunch::HasCmdMetaCharacter("C:\\My Game (x86)\\a-b_c.cpp"));
    }
}

TEST_SUITE("P4vLaunch::custom command, joined quotes and other programs") {
    using P4vLaunch::BuildCustomCommand;
    using P4vLaunch::WouldRunAsCommand;

    TEST_CASE("a value next to another quoted part stays one argument") {
        CHECK(BuildCustomCommand("p \"C:\\my root\\sub\"{file}", "a -phost:1666 b", 1, "").Args ==
              "\"C:\\my root\\suba -phost:1666 b\"");
        CHECK(BuildCustomCommand("p \"C:\\my root\\\\\"{file}", "a b", 1, "").Args == "\"C:\\my root\\a b\"");
        CHECK(BuildCustomCommand("p {file}{cl}", "a b", 1, "c d").Args == "\"a bc d\"");
        CHECK(BuildCustomCommand("p {file}\" x y\" z", "a b", 1, "").Args == "\"a b x y\" z");
        CHECK(BuildCustomCommand("p {file} \"x y\"", "a b", 1, "").Args == "\"a b\" \"x y\"");
        // An empty value leaves no \"\" between the runs around it.
        CHECK(BuildCustomCommand("p \"{file}\"{cl}\"{file}\"", "a b", 1, "").Args == "\"a ba b\"");
        CHECK(BuildCustomCommand("p \"C:\\my root\\\\\"{cl}\"{file}\"", "a b", 1, "").Args == "\"C:\\my root\\a b\"");
        // A backslash before the join stays one when a quote follows after all.
        CHECK(BuildCustomCommand("p \"C:\\r\\\\\"{cl}\"{cl}\" {file}", "a b", 1, "").Args == "\"C:\\r\\\\\" \"a b\"");
        CHECK(BuildCustomCommand("p \"C:\\r\\\\\"{cl}\"\\\"x\" {file}", "a b", 1, "").Args ==
              "\"C:\\r\\\\\\\"x\" \"a b\"");
        CHECK(BuildCustomCommand("p \"{cl}\" {file}", "a b", 1, "").Args == "\"\" \"a b\"");
    }

    TEST_CASE("a value with a character at which cmd.exe splits arguments is quoted") {
        CHECK(BuildCustomCommand("p.bat {file}", "C:\\x;-phost:1666,y=z.cpp", 1, "").Args ==
              "\"C:\\x;-phost:1666,y=z.cpp\"");
    }

    TEST_CASE("a web address opens as one, with the value encoded and the server its own") {
        const P4vLaunch::CustomCommand swarm = BuildCustomCommand("https://swarm/changes/{cl}", "", 1, "7");
        CHECK(swarm.Result == P4vLaunch::CustomCommand::Status::Ok);
        CHECK(swarm.Url == "https://swarm/changes/7");
        CHECK(swarm.Exe.empty());
        CHECK(BuildCustomCommand("https://swarm/files/{file}?line={line}", "a b/c&d#e", 3, "").Url ==
              "https://swarm/files/a%20b/c%26d%23e?line=3");
        CHECK(BuildCustomCommand("https://{file}/x", "evil.example", 1, "").Url.empty());
        CHECK(BuildCustomCommand("https://swarm{cl}/x", "", 1, "@evil.example").Url.empty());
        CHECK(BuildCustomCommand("https://swarm{cl}", "", 1, ".evil.example").Url.empty());
    }

    TEST_CASE("a template that starts a shell gets only values the shell reads as text") {
        const char* const shells[] = {
            "cmd.exe", "C:\\Windows\\System32\\CMD.EXE", "cmd", "powershell.exe", "pwsh", "bash.exe", "wt.exe"};
        for (const char* shell : shells) {
            CAPTURE(shell);
            CHECK(WouldRunAsCommand(shell, "C:\\a&calc&.cpp"));
            CHECK(WouldRunAsCommand(shell, "a;calc"));
            CHECK(WouldRunAsCommand(shell, "//depot/x -p rsh:calc.exe"));
            CHECK(WouldRunAsCommand(shell, "$(calc)"));
            CHECK(WouldRunAsCommand(shell, "a'b"));
            CHECK_FALSE(WouldRunAsCommand(shell, "//depot/My Game/a-b_c.cpp"));
            CHECK_FALSE(WouldRunAsCommand(shell, "12345"));
        }
        CHECK_FALSE(WouldRunAsCommand("C:\\p4\\p4vc.exe", "C:\\a&b.cpp"));
        CHECK(WouldRunAsCommand("C:\\p4\\p4vc.bat", "C:\\a&b.cpp"));
    }

    TEST_CASE("a shell or batch file that another program of the template starts counts too") {
        const char* const templates[] = {"conhost.exe cmd.exe /c p4 annotate {file}",
                                         "conhost.exe \"C:\\Windows\\System32\\cmd.exe\" /c p4 annotate {file}",
                                         "git-bash.exe -c \"p4 annotate {file} | less\"",
                                         "launcher.exe --shell=pwsh {file}",
                                         "launcher.exe \"C:\\Program Files\\Python311\\python311.exe\" show.py {file}",
                                         "ssh.exe host p4 annotate {file}",
                                         "plink.exe host p4 annotate {file}"};
        for (const char* line : templates) {
            CAPTURE(line);
            const std::string exe = BuildCustomCommand(line, "x", 1, "").Exe;
            CHECK(WouldRunAsCommand(exe, "C:\\a&calc&.cpp", line));
            CHECK(WouldRunAsCommand(exe, "C:/x/$(calc).cpp", line));
            CHECK_FALSE(WouldRunAsCommand(exe, "//depot/My Game/a-b_c.cpp", line));
            CHECK_FALSE(WouldRunAsCommand(exe, "", line));
        }
        const char* const batch = "conhost.exe C:\\tools\\show.CMD {file}";
        CHECK(WouldRunAsCommand("conhost.exe", "C:\\a&calc&.cpp", batch));
        CHECK_FALSE(WouldRunAsCommand("conhost.exe", "C:\\it's (1).cpp", batch));
    }

    TEST_CASE("a batch file whose template escapes a quote takes only plain values") {
        // cmd.exe does not know \\", so such a value may stand outside the quotes it sees.
        const std::string file = "//depot/a)else(calc.exe/b.cpp";
        for (const char* line : {"C:\\p4v.bat -cmd \"annotate \\\"{file}\\\" -i\"", "C:\\p4v.bat \\\"{file}\\\"",
                                 "C:\\p4v.bat ^\"{file}^\"", "C:\\p4v.bat \\{cl}\"{file}\""}) {
            CAPTURE(line);
            CHECK(WouldRunAsCommand("C:\\p4v.bat", file, line));
            CHECK_FALSE(WouldRunAsCommand("C:\\p4v.bat", "//depot/My Game/a.cpp", line));
            CHECK_FALSE(WouldRunAsCommand("C:\\p4v.exe", file, std::string("C:\\p4v.exe") + (line + 10)));
        }
        CHECK_FALSE(WouldRunAsCommand("C:\\p4v.bat", file, "C:\\p4v.bat \"{file}\""));
    }

    TEST_CASE("only a value the template uses is checked") {
        using P4vLaunch::TemplateWouldRunValue;
        const char* const odd = "C:\\R&D\\a.cpp";
        CHECK_FALSE(TemplateWouldRunValue("python.exe", "python.exe show.py {cl}", odd, "123"));
        CHECK(TemplateWouldRunValue("python.exe", "python.exe show.py {file}", odd, "123"));
        CHECK(TemplateWouldRunValue("python.exe", "python.exe show.py {cl}", "a.cpp", "1&calc"));
        CHECK(TemplateWouldRunValue("python.exe", "python.exe show.py {cl} {file}", odd, "123"));
    }

    TEST_CASE("an editor or P4V template takes any path") {
        for (const char* line : {"Code.exe -g \"{file}\":{line}", "p4vc.exe timelapse \"{file}\"",
                                 "devenv.exe /edit {file}", "C:\\shell\\commander.exe {file}"}) {
            CAPTURE(line);
            const std::string exe = BuildCustomCommand(line, "x", 1, "").Exe;
            CHECK_FALSE(WouldRunAsCommand(exe, "C:\\R&D\\it's (1) $x -y.cpp", line));
        }
    }

    TEST_CASE("a template with doubled quotes takes only plain values") {
        // Programs disagree on whether `""` leaves the quoted part, so a space in the value could split it.
        const char* const line = "tool.exe \"\"\"{file}\"";
        CHECK(WouldRunAsCommand("tool.exe", "C:\\a -x b.cpp", line));
        CHECK_FALSE(WouldRunAsCommand("tool.exe", "C:\\a\\b.cpp", line));
    }
}
