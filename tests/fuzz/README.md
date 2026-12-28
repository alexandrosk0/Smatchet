# tests/fuzz — libFuzzer harness

Coverage-guided fuzz drivers over Smatchet's **untrusted-byte parsers** — the
functions that decode attacker-controllable input (downloaded attachment bytes,
streamed AI responses, pasted callstacks). Slice E2 of the testing-surface
roadmap (`docs/guides/testing-surface.md` §6 P1 Gap 3; `security.md` §59-60).

## How it builds

Drivers compile **only** under the `ninja-fuzzer-linux` preset
(`SMATCHET_SANITIZER=fuzzer`) — native Clang on Linux with
`-fsanitize=fuzzer,address,undefined`. `-fsanitize=fuzzer` both instruments
coverage and links libFuzzer's `main()`, which repeatedly calls each driver's
`LLVMFuzzerTestOneInput`. `SMATCHET_BUILD_APP=OFF` skips GLFW/ImGui/Lua/whisper so
no X11/OpenGL `-dev` packages are needed (the parsers are ImGui-free Core).

The preset is **Clang-on-Linux only**: `cmake/Sanitizers.cmake` FATALs on MSVC /
clang-cl. On a Windows dev box you cannot build these locally — the CI lane
(`.github/workflows/fuzz-smoke.yml`, ubuntu) is the build validator. The lane is
**advisory** (not on the `develop` merge-gate).

```bash
# Linux clang toolchain:
sudo apt-get install -y clang lld ninja-build
cmake --preset ninja-fuzzer-linux
cmake --build --preset ninja-fuzzer-linux        # builds every fuzz_* driver
ctest --preset ninja-fuzzer-linux                # -runs=0 smoke (loads seeds, exits 0)
# Equivalent non-preset form fuzz-smoke.yml uses (cd into the build dir):
#   ( cd build/ninja-fuzzer-linux && ctest --output-on-failure )

# Real time-boxed run of one driver:
./build/ninja-fuzzer-linux/tests/fuzz/fuzz_image_dims \
    tests/fuzz/corpus/image_dims -max_total_time=60
```

## Targets

| Driver | Parser under test | Status |
|---|---|---|
| `fuzz_image_dims` | `image_dim::ParseImageDimensionsFromBytes` (PNG/GIF/WEBP/JPEG headers) | E2a (shipped, #1296) |
| `fuzz_cpp_lex` | `CppLexLine` / `CppLexCallstackLine` (annotate syntax highlighter) | E2b PR 2a (#1301) |
| `fuzz_callstack` | `ParseCallstackText` (pasted stack frames) | E2b PR 2a (#1301) |
| `fuzz_markdown_adf` | `MarkdownConvert::MarkdownToAdf` (md4c) | E2b PR 2a (#1301) |
| `fuzz_ai_sse` | `AiSseParser::Feed` (SSE stream) | E2b PR 2b (#1301) |
| `fuzz_ai_ndjson` | `AiNdjsonParser::Feed` (NDJSON stream) | E2b PR 2b (#1301) |
| `fuzz_github_map` | `smatchet::github::Map*JsonToCachedTicket` + GraphQL→REST adapters | E2c PR 3 (#1627) |
| `fuzz_plane_map` | `smatchet::plane::MapPlaneWorkItem*ToCachedTicket` + pagination/query | E2c PR 3 (#1627) |
| `fuzz_linear_map` | `smatchet::linear::MapLinearIssueNode(s)ToCachedTicket`, `FieldChangesFromLinearIssue`, `ActivityFromLinearIssue` | E2c PR 3 (#1627) |
| `fuzz_jql_escape` | `tracker_jql::QuoteLiteral` (JQL-injection escaper) | monkey Layer 3 (#1637) |
| `fuzz_ai_error_redact` | `smatchet::ai::pure::RedactProviderErrorBody` (secret redaction) | monkey Layer 3 (#1637) |
| `fuzz_ai_endpoint_sanitize` | `SanitizeAiEndpointUrl` / `ExtractUrlHost` (config-write SSRF) | monkey Layer 3 (#1637) |
| `fuzz_locale_format_guard` | `smatchet::l10n::ConversionSpecifiers` / `FormatSpecifiersMatch` (locale format-string guard) | E2d (this PR) |
| `fuzz_jira_map` | `smatchet::jira::AppendCachedTicketFromJiraSearchIssue` + `FindJiraTransitionId` / `ParseAvailableTransitionTargets` | Jira consuming layer |
| `fuzz_jira_field_catalog` | `TrackerFieldCatalogPure` (`ParseFieldDefinition`, `ApplyCreateMetaToCatalog`, issue-type / component / board / sprint builders) | Jira consuming layer |
| `fuzz_bounded_json` | `smatchet::json_safe::ParseBounded` / `ParseBoundedOrDiscarded` (the bounded parse every untrusted JSON ingress routes through; the first two input bytes set the depth and node caps) | command-input hardening |
| `fuzz_duration_parse` | `TicketGridDurationSortPure::ParseDurationToSecondsForSort` (grid sort duration parser) | CPP_CODE_AUDIT.md #3/#19 |
| `fuzz_semver_parse` | `smatchet::version::ParseSemanticVersion` (update-check release tag) | CPP_CODE_AUDIT.md #17 |
| `fuzz_icon_origin` | `SmatchetFieldIconRender::detail` `ParseHttpOrigin` / `IconUrlHostAllowed` / `ResolveJiraIconUrlReference` / `EnsureSiteOrigin` / `DescribeIconUrlRefusal` (priority-icon same-origin check) | #2560 follow-up |

`fuzz_icon_origin` checks invariants as well as looking for crashes. Its input is `<domain>\n<iconUrl>`, or just an
`iconUrl` checked against a fixed site. It aborts on any of these violations:

- An accepted URL contains a backslash, or its authority contains `@`, `%`, whitespace or a control byte.
- An accepted URL's origin differs from the site's.
- A resolved reference is neither an accepted URL nor the site origin joined to a `/path` reference.
- `EnsureSiteOrigin` returns a different result when applied a second time.

Its first run found that last case: a domain saved as `host \` came back as `https://host ` with a trailing space,
which no icon URL could match. The fix is covered by `corpus/icon_origin/site_trailing_ws_behind_slash`.

The three E2c drivers fuzz the tracker-response **consuming** layer — the pure
JSON→`CachedTicket` mappers that walk an already-parsed DOM with structural
assumptions (labels as objects-or-strings, Plane's detail-vs-flat field
fallbacks, nested `state`/`assignee` sub-objects, string-sliced `repository_url`
ids). The raw `json::parse` on each tracker HTTP body is already depth/node-bounded
by `json_safe::ParseBounded` (the `bare-json-parse-untrusted` lint), so each driver
feeds fuzz bytes through `ParseBounded` first — exactly what the production fetcher
hands the mapper — then drives every pure entry point on the resulting `json`.

The two Jira drivers fuzz the same layer for Jira, but their closure is heavier:
both reach the field-value parser, which loads its templates through
`ConfigManager`, so they link the cpr/ImGui-free closure the `ninja-test-linux`
subset links for `JiraIssueMappingPure` (the `ConfigManager` split TUs, the
Comments pipeline and the Markdown engines). Their first run found a real bug:
`ParseJsonIntLoose` cast an out-of-range float board id straight to `int`
(undefined behaviour); the seed `corpus/jira_field_catalog/board_float_id_overflow`
keeps it fixed. The nightly later found the same class one call up: the comment
thread read `comment.total` with `.value<int>()`, undefined behaviour for `1e77`;
it now goes through `ParseJsonIntFieldLoose`, and
`corpus/jira_map/comment_total_out_of_range` keeps it fixed (#2363).
Read a tracker-sent number with the range-checked `ParseJsonInt*Loose` helpers, never
`value(key, int)` or an unguarded `get<int>()`.

## MCP requests

The MCP server's request handling needs a live `AppController`, so it has no driver here. It is mutated by
`tests/Plugins/Mcp/McpRequestFuzz.posix.test.cpp` in `SmatchetCommandsTests` instead: raw HTTP requests through the
server's real routes, in memory, from a fixed seed. That run is not coverage-guided; the file's header shows how to
start a longer one.

## Adding a driver

1. Write `fuzz_<name>.cpp` with `extern "C" int LLVMFuzzerTestOneInput(const
   uint8_t* data, size_t size)` — build a value from `data`/`size`, call the
   parser, return 0. Never assume `size > 0`; the parser must tolerate empty.
2. Add a `smatchet_add_fuzz_target(fuzz_<name> SOURCES ... INCLUDES ... CORPUS
   <name>)` call in `CMakeLists.txt` (link the parser's minimal ImGui-free .cpp
   closure).
3. Drop a few valid seed inputs in `corpus/<name>/`. The CI lane auto-discovers
   any `fuzz_*` binary — no workflow edit needed.

## Corpus

`corpus/<target>/` holds seed inputs that prime libFuzzer's coverage frontier.
Seeds are committed (small, valid examples of the format); crashes found in CI
are uploaded as artifacts and should be added as regression seeds once fixed.
