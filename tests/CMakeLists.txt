include(FetchContent)

# Before the early returns below, so that every preset with tests runs it.
add_subdirectory(compile_fail)

# doctest — header-only C++ unit test framework. Latest stable v2.4.x.
# Pinned to the exact commit the v2.4.11 lightweight tag resolves to (reproducible
# builds / supply chain) — same content the floating tag points to today, zero
# behaviour change. Lightweight tag; resolved via:
# git ls-remote https://github.com/doctest/doctest.git refs/tags/v2.4.11
smatchet_fetch_status("Fetching doctest...")
FetchContent_Declare(doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG ae7a13539fb71f270b87eb2e874fbac80bc8dda2  # doctest v2.4.11
    GIT_SUBMODULES "")  # #1031: skip `git submodule update` (doctest has none) so a fresh
                        # worktree configure under bash+vcvars doesn't die in git-sh-setup.
FetchContent_MakeAvailable(doctest)

# ============================================================================
# Curated ThreadSanitizer subset (hardening #10 + multi-grid Slice-5 TSan).
#
# When the headless Linux Clang TSan preset (ninja-tsan-linux) is active, build
# ONLY SmatchetTsanTests over the portable, ImGui-FREE threading subset and skip
# the full SmatchetTests rig entirely (it links ImGuiLib → GLFW/X11/OpenGL, which
# we deliberately do not configure on the Linux runner — see SMATCHET_BUILD_APP in
# the root CMakeLists). Gated on UNIX so a Windows tsan misconfig can never reach
# here (MSVC no-ops TSan in cmake/Sanitizers.cmake anyway).
#
# Scope rationale: this subset is the genuinely-decoupled threading surface —
# each TU below pulls NO ImGui and NO cpr header. The GridLiveContext /
# TicketSyncService sync layer (ADR-0012 atomic backend-swap race, ADR-0020
# ISyncCache seam) is now IN scope. Two prior blockers were cleared: (1) the ImGui
# coupling (TicketSyncService → SmatchetToastManager::Push → SmatchetToast.h →
# <imgui.h>) was decoupled in #1318; (2) the residual cpr coupling — TicketSyncService
# classified transport errors via a text heuristic declared in TrackerHttpUtils.h, which
# #includes <cpr/cpr.h> at the header level — was cleared by moving classification to the
# structured TrackerError kind (cpr-free) and swapping the
# include. A BFS include-taint scan of the full post-swap compile closure confirmed it
# reaches zero cpr/imgui/GLFW/glad/OpenGL headers. Tests construct via header-only
# fakes (FakeTicketSyncDeps / FakeTrackerClient / FakeSyncCache) — no SQLite, no HTTP
# at runtime. See docs/plans/active/build-quality-velocity-hardening.md § Verification
# (#10) and the debt-ledger TSan-subset-expand entry.
#
# smatchet_apply_sanitizers() (cmake/Sanitizers.cmake, included at root) appends
# -fsanitize=thread -fno-omit-frame-pointer (compile) + -fsanitize=thread (link)
# PRIVATE to this target under a non-MSVC compiler.
# ============================================================================
# ============================================================================
# libFuzzer harness (Slice E2 — testing-surface.md §6 P1 Gap 3).
#
# When the headless Linux Clang libFuzzer preset (ninja-fuzzer-linux) is active,
# build ONLY the fuzz drivers under tests/fuzz/ and skip the full SmatchetTests
# rig (it links ImGuiLib → GLFW/X11/OpenGL, deliberately not configured on the
# Linux runner — see SMATCHET_BUILD_APP in the root CMakeLists). Mirrors the tsan
# guard below. Gated on UNIX so a Windows fuzzer misconfig can never reach here
# (cmake/Sanitizers.cmake FATALs on MSVC/clang-cl anyway). The doctest rig is not
# linked; libFuzzer supplies main() via -fsanitize=fuzzer.
# ============================================================================
if(UNIX AND DEFINED SMATCHET_SANITIZER AND SMATCHET_SANITIZER STREQUAL "fuzzer")
    add_subdirectory(fuzz)
    return()
endif()

# SMATCHET_CORE_TEST_SUBSET (finding C3 / Proposal P6): build the SAME curated
# ImGui-free Core unit-test subset WITHOUT a sanitizer — the fast runnable unit
# signal for a linux-container environment (preset ninja-test-linux), where the
# MSVC test presets + the ImGui doctest rig are [n/a]. smatchet_apply_sanitizers()
# is a no-op when SMATCHET_SANITIZER is off (cmake/Sanitizers.cmake), so this one
# block serves both the nightly TSan lane and the plain per-PR test lane, and the
# subset can never silently diverge between them.
# Exception: posix-core-check keeps the full rig under tsan too. SmatchetCommandsTests links that
# preset's core archive, and the nightly TSan lane runs its AppController cases.
option(SMATCHET_CORE_TEST_SUBSET "Build only the curated ImGui-free Core unit-test subset (SmatchetTsanTests target), no sanitizer" OFF)
if(UNIX AND NOT SMATCHET_BUILD_POSIX_CORE_CHECK AND
   ((DEFINED SMATCHET_SANITIZER AND SMATCHET_SANITIZER STREQUAL "tsan") OR SMATCHET_CORE_TEST_SUBSET))
    add_executable(SmatchetTsanTests
        test_main.cpp
        # --- Pure-logic units (no threads) — prove the subset compiles + links
        #     under -fsanitize=thread end-to-end on the runner (pipeline de-risk).
        Core/TrackerLabelsPure.test.cpp
        Core/TrackerLabelListPure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerLabelsPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerLabelListPure.cpp"
        Core/TrackerDateTimePure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerDateTimePure.cpp"
        # Input UX Wave 2 piece 4.5: the parse-and-explain layer (durations, dates, issue references,
        # site URLs, executable paths, query structure). Pure and ImGui-free, so the Linux subset runs it.
        Core/TrackerFieldValueParseExplain.test.cpp
        Core/TrackerInputNormalisePure.test.cpp
        Core/JqlQueryValidatePure.test.cpp
        # Worklog Save validation (header-only, ImGui-free); reads durations through
        # the parse-and-explain layer above, so the natural spellings (#38) are covered on Linux too.
        Core/SmatchetWorklogSubmitPure.test.cpp
        # The shared text field's rules (Ui/SmatchetInputPure.h; header-only, ImGui-free).
        Core/SmatchetInputPure.test.cpp
        # The dialog keys: Esc, caret, confirm and mute rules, Zen mode's Esc Esc (Ui/DialogKeysPure.h; header-only).
        Core/DialogKeysPure.test.cpp
        # The OS file-drop seam's routing (Ui/FileDropRoutingPure.h; ImGui-free).
        Core/FileDropRoutingPure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/FileDropRoutingPure.cpp"
        # Work item 02 — pure helpers for OS drops (DroppedTextPure.h): drop kind, drop effect
        # (never move), the bounded UTF-16 text decode, the split of a dropped entry list into
        # paths and link text. Closure: ClipboardImagePure + ImageDimensionsPure, linked below.
        Core/DroppedTextPure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/DroppedTextPure.cpp"
        # The grid search box's mode decision (header-only; reuses ExtractIssueKeyPrefix and the key parsers).
        Core/GridSearchInputClassifier.test.cpp
        # The facet chips' decisions (header-only Ui/GridFacetChipsPure.h).
        Core/GridFacetChipsPure.test.cpp
        # The line under the grid search box: which message shows, and the tracker-refusal watch (header-only).
        Core/GridSearchBoxPure.test.cpp
        # Which system fonts hold the Chinese, Japanese and Korean glyphs, in which order (header-only).
        Core/CjkFontFilesPure.test.cpp
        # Preferences save: trim + site-URL normalisation (the helpers are inline in a private header).
        Core/PreferencesCredentialTrim.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParseExplain.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParseExplainText.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerInputNormalisePure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JqlQueryValidatePure.cpp"
        # Scenario capture-size parse + the request-vs-achieved verdict (#2092). Pure,
        # ImGui-free, no threads — belongs in the portable subset so the contract that
        # keeps bucket-C from comparing wrong-sized captures is covered on Linux too,
        # not only in the Windows-only full rig.
        Core/ScenarioCaptureSizing.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Scenarios/ScenarioCaptureSizing.cpp"
        # Bottom-panel drag-to-hide / drag-to-reveal gesture thresholds — header-only,
        # ImGui-free, no threads (SmatchetBottomPanelDragPure.h), so the P4V-style
        # gesture contract is covered on the Linux subset too.
        Core/SmatchetBottomPanelDragPure.test.cpp
        # Status bar auto-hide state machine (StatusBarAutoHidePure.h) — ImGui-free header-only.
        # Covers visibility flash, hover dwell, pointer reveal, and signal tracking.
        Core/StatusBarAutoHidePure.test.cpp
        # Status bar grid row count ("N rows" / "X of N rows") — ImGui-free header-only.
        Core/StatusBarRowCountPure.test.cpp
        # Local cache location planner (Persistence/LocalCacheDbPathPure.h) — header-only, lexical, no I/O.
        Core/LocalCacheDbPathPure.test.cpp
        # Shared http/https/mailto policy for links handed to the OS open verb — header-only, no I/O.
        Core/ExternalUrlPolicyPure.test.cpp
        # The xdg-open / open launcher shared by links and attachments (#2702): POSIX child reaping.
        Core/SystemOpener.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/SystemOpener.cpp"
        # Cache status vocabulary + recovery record + startup notice wording (Persistence/LocalCacheStatusPure.h).
        Core/LocalCacheStatusPure.test.cpp
        # Desktop touchscreen gestures (TouchGesturePure.h: tap / long-press / pan / fling) and
        # touch-sized hit targets (Ui/TouchSizingPure.h) — header-only, ImGui-free, no threads.
        Core/TouchGesturePure.test.cpp
        Core/TouchSizingPure.test.cpp
        # Keyboard-gesture latch (Ui/GestureKeysPure.h) — header-only, ImGui-free, no threads.
        Core/GestureKeysPure.test.cpp
        # Drag-to-paint checkbox gesture (click a checkbox and drag across its neighbours to
        # set the whole run) — header-only, ImGui-free, no threads
        # (SmatchetDragCheckboxPure.h); the ImGui wrapper SmatchetDragCheckbox.h feeds live
        # hit-testing into these decisions.
        Core/SmatchetDragCheckboxPure.test.cpp
        # Gap map Tier 1 #3 — grid-cell render-model builders (untrusted tracker-value parsing).
        # No threads; proves the pure TU compiles/links under TSan and runs its doctests on the
        # Linux subset (TrackerFieldValueParser/Utils closure already linked below).
        Core/TrackerGridFieldDisplayPure.test.cpp
        # column-view-save-simplification: ViewColumnsPure.h is header-only (inline
        # functions over ViewDefinition/ViewColumn + StringUtil.h's canonicalizers), no
        # threads, no .cpp to link — belongs in the portable subset so the launch-phantom-
        # dirty / Save-reshuffles-columns regression coverage actually runs somewhere in a
        # linux-container session instead of only compiling (SmatchetTests, which does run
        # it, links ImGuiLib → GLFW/X11/OpenGL and is Windows-only — a bug in this file
        # silently passed a "397/397" Linux run and was only caught by CI on Windows).
        Core/ViewColumnsPure.test.cpp
        # Grid header drag-reorder target + edge auto-scroll + display-order predicates
        # (GridColumnOrderPure.h) — header-only, ImGui-free, no threads.
        Core/GridColumnOrderPure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerGridFieldDisplayPure.cpp"
        # Gap map Tier 1 #5 — the JQL / Plane query-suggest engines behind their catalog-vector
        # seams (keystroke-frequency untrusted-input parsers), + their shared-helper closure
        # (TrackerQuerySuggestCommon + JqlEscape — cpr/ImGui-free). No threads.
        Core/JqlSuggestEnginePure.test.cpp
        Core/PlaneQuerySuggestEnginePure.test.cpp
        # Readable echo of the account ids a user-field clause carries — pure string
        # transform over the user catalog; links the same suggest-helper closure.
        Core/JqlUserDisplayPure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JqlUserDisplayPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JqlSuggestEnginePure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneQuerySuggestEnginePure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerQuerySuggestCommon.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JqlEscape.cpp"
        # Work item 02 (Jira link gesture) — the parser and planner over dropped / pasted text:
        # untrusted-input string code, no threads, no cpr/ImGui. Closure: JqlEscape +
        # TrackerFieldValueParseExplain, both linked above.
        Core/JiraLinkGesturePure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/HttpsAuthorityPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraLinkGesturePure.cpp"
        # Work item 02 — the link gesture's session data and pure predicates (Ui/LinkGestureSession.h) and
        # its text slot (Ui/SmatchetLinkGesture.h): ImGui-free; closure is the parser above, the Config TUs
        # and Logger, all linked in this subset.
        Core/LinkGestureSession.test.cpp
        Core/LinkGestureTrackers.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetLinkGestureTrackers.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetLinkGestureDrop.cpp"
        # Grid text-filter predicate lifted out of SmatchetActiveProjectGridTable.cpp — full-text
        # match over the ticket id + every displayable field value (raw JSON payloads are skipped;
        # user fields arrive as display names). Self-contained, no extra closure to link.
        Core/TicketGridFilterPure.test.cpp
        # The shared matcher the filter above and every picker match through (TextMatchPure.h).
        Core/TextMatchPure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/TicketGridFilterPure.cpp"
        # The grid's "every cell read-only because of the field catalog" test and the cue it shows
        # above the table (TicketGridModel.h). Header-only decisions; no production .cpp to link.
        Core/PaneCatalogReadOnly.test.cpp
        # Gap map Tier 1 #6 — the merge-watch notify endpoint's request-validation core
        # (SECURITY_AUDIT-flagged localhost listener). Pure decision surface; no httplib.
        Core/MergeWatchNotifyPure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/MergeWatchNotifyPure.cpp"
        # linear-tracker-backend.md Slice 1 — pure GraphQL/parse helpers.
        Core/LinearClientHelpers.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearClientHelpers.cpp"
        Core/LinearIssueMappingPure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearIssueMappingPure.cpp"
        Core/LinearQueryFromJql.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearQueryFromJql.cpp"
        # The clause editor behind the grid's facet chips (input UX Wave 3). It runs both subset
        # translators, so the GitHub one rides along; GitHubClientHelpers.cpp is linked below.
        Core/KeyListQueriesPure.test.cpp
        Core/QueryFacetClausesPure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/QueryFacetClausesPure.cpp"
        # Views that name their issues: the exact query form, the place it belongs to, and its sync. The key parsers
        # (GitHubClientHelpers.cpp) and the host grammar (HttpsAuthorityPure.cpp) are linked here already.
        Core/NamedIssueView.test.cpp
        Core/TrackerWebAddressPure.test.cpp
        Core/NamedIssueSync.test.cpp
        Core/PaneRowRule.test.cpp
        Core/TrackerLinkGesturePure.test.cpp
        Core/TrackerLinkPlaces.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/NamedIssueView.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/PaneRowRule.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/TrackerLinkPlaces.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerLinkGesturePure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerWebAddressPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneIssueMappingPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubQueryFromJql.cpp"
        Core/JiraErrorMessagePure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraErrorMessagePure.cpp"
        # multi-grid-tabs.md Slice 5a — pure hidden-pane LRU eviction decision
        # (header-only; no extra .cpp). No threads — proves the policy compiles +
        # links cleanly under -fsanitize=thread end-to-end on the runner.
        Core/GridPaneEvictionPolicy.test.cpp
        # issue #1457 — gridContexts_ map-structure race (User Info worker snapshot-find
        # vs UI-thread retire-erase / emplace). Seam-level fixture mirroring the map-mutex
        # discipline; header-only (no product .cpp), highest-value being the TSan pass.
        Core/GridContextsMapRace1457.test.cpp
        # issue #2144 — Lua scripts-root derivation (answerable before Initialize latches
        # luaScriptsDirectory_; empty rather than cwd-relative when nothing is configured).
        # Header-only pure decision, no threads — carried here so the Linux container runs it.
        Core/LuaScriptsRootPure.test.cpp
        # MainThreadDispatcher: the keystone of the UI-thread-marshalling discipline. Every
        # cross-thread g_ui write (AiAssistant streaming MakeOnDelta, merge-watch notify, sync
        # toasts) is race-free ONLY because workers PostToMainThread and the UI thread runs the
        # lambda inside Drain(). This case hammers PostToMainThread from N producers + QueueLen()
        # from a reader against a single Drain()-ing thread, with a NON-atomic canary that is
        # race-free iff Drain serialises tasks onto one thread. Header-only product surface
        # (MainThreadDispatcher.h); the SMATCHET_UI_PERF_SCOPE in Drain() pulls UiPerfMonitor.cpp
        # (ImGui-free), linked just below.
        Core/MainThreadDispatcherConcurrent.test.cpp
        # Grid CSV/TSV copy helpers + the spreadsheet formula guard (#2337). Header-only and ImGui-free.
        Core/GridCopyPure.test.cpp
        # Grid cell-cursor math: moves at the edges, Tab wrap, skip-read-only sweep, range extend, paste plan (input UX Wave 3). Header-only.
        Core/GridCursorPure.test.cpp
        # Grid undo history (Ui/GridUndoPure.h): bounded stack, landed/failed settling, newest-take, inverse (input UX Wave 3). Header-only.
        Core/GridUndoPure.test.cpp
        # Queue rows of edits that are still in memory (Sync/HeldFieldEditRows.h, Ui/KeptEditRows.h). Header-only.
        Core/HeldFieldEditRows.test.cpp
        Core/KeptEditRows.test.cpp
        # Edit menu enabled state (Ui/EditMenuPure.h): which Edit items are on (audit #159). Header-only.
        Core/EditMenuPure.test.cpp
        # Copy-on-write sink list behind the automation error / Lua log sinks (#2307); its concurrent
        # register-vs-invoke case is a TSan target. Header-only.
        Core/StringSinkList.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/UiPerfMonitor.cpp"
        # --- LocalCacheManager: SQLite-backed ticket cache carrying std::mutex /
        #     std::atomic state — real ThreadSanitizer surface. ImGui-free closure:
        #     LocalCacheManager.cpp + IssueDraft.cpp + Logger.cpp (header deps only).
        Core/LocalCacheManager.test.cpp
        # multi-grid-tabs.md Slice 5 TSan pass — concurrent GetAllTickets (seed-reader
        # background task) + SaveTicket (UI-thread write) from two std::threads sharing
        # one LocalCacheManager instance. LCM.cpp already linked above; no extra .cpp.
        Core/LocalCacheConcurrentSeed.test.cpp
        # One shared connection, serialized: rollback isolation, no nested BEGIN, re-entry throws.
        Core/LocalCacheManagerConnectionSerialization.test.cpp
        # Interruptible open: OpenOptions::Abort ends a wait on a locked file promptly.
        Core/LocalCacheManagerOpenOptions.test.cpp
        # Release gate R4: the cache format version (PRAGMA user_version) and the schema snapshot.
        Core/LocalCacheFormatVersion.test.cpp
        Core/ReleaseFixturesCompat.test.cpp
        Core/CacheSchemaSnapshot.test.cpp
        Core/LocalCacheManagerSalvage.test.cpp
        Core/LocalCacheManagerPendingActionsPersist.test.cpp
        # One-time import of a legacy cache into its planned location (read-only source, init-lock, no-replace publish).
        Core/LocalCacheLocationMigration.test.cpp
        Core/LocalCacheRollback.test.cpp
        Core/LocalCacheQueueSurvival.test.cpp
        # lookup_cache (Pillar 6 offline lookups), in-memory cases — LocalCacheManager_Lookup.cpp
        # linked below.
        Core/LocalCacheManagerLookup.test.cpp
        # ticket_sync_meta + the chunked GetTicketsByIds IN-list read (RP-1).
        Core/LocalCacheTicketSyncMeta.test.cpp
        # Retention of unused cache namespaces: the pure decision and the queue-safe chunked purge (RP-5).
        Core/CacheRetentionPolicyPure.test.cpp
        Core/LocalCacheRetention.test.cpp
        # Incremental auto-vacuum on a new file, and the step that returns free pages after a purge (RP-6).
        Core/LocalCacheVacuum.test.cpp
        # Header-only pure logic of the pane roster read: the saved-row overlay of the refresh gate and the
        # owned-ids read decision (cache-hardening RP-2), so the Linux lane runs them.
        Core/ActiveRowMerge.test.cpp
        Core/TicketRosterFilterPure.test.cpp
        # Each pane's owned id set across restarts (RP-4): the store's restore seam and the saved payload codec, both
        # header-only.
        Core/PaneOwnedTicketIdStore.test.cpp
        Core/PaneOwnedIdsPayloadPure.test.cpp
        Core/PaneQueryPure.test.cpp
        Core/LuaFieldCacheKeyPure.test.cpp
        Core/LocalCacheIdentityRekey.test.cpp
        # ISyncCache dual-impl contract (real LocalCacheManager + FakeSyncCache), incl. the pending-action
        # queue — runs here too so the Linux lane covers the real SQLite half.
        Core/SyncCacheContract.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_Lookup.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_Tickets.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_LeftViewHistory.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_PendingActions.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_PendingQueues.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_QueueDiscards.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_Salvage.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_SchemaShape.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_Retention.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheLocationMigration.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_QueueCarryOver.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheQueueCopy.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheOlderFile.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheQueueLedger.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/DraftStore.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_CacheIdentity.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/IssueDraft.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Logger.cpp"
        # Logger.cpp now routes the file sink through RedactLogLine (audit
        # 2026-06-13 LOW) — link the pure redactor so the closure resolves.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Privacy/TextRedaction.cpp"
        # debug.log_tail selection (header-only over Logger's ring). ImGui-free and
        # allocation-light, so it rides this curated subset — which also gives the
        # Linux ninja-test-linux lane a runnable signal for it, not just Windows.
        Core/LogTailSelect.test.cpp
        # RedactLogLine scans (#2304) and the callstack format scans (#2311), each checked
        # against the std::regex code it replaced. Pure and ImGui-free, so the Linux lanes run
        # them too, not only the Windows rig (where the MSVC 14.51 regex limit was found).
        Core/TextRedactionScan.test.cpp
        Core/CallstackParserScan.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/CallstackParser.cpp"
        # The p4 output parsers checked against the patterns that define their formats. Pure.
        Core/P4AnnotateParseScan.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/P4AnnotateParse.cpp"
        # --- Sync layer: the ADR-0012 atomic backend-swap race + ADR-0020 ISyncCache
        #     seam. GridLiveContext owns the live TicketSyncService (atomic Backend slot,
        #     latched strong handles surviving live swaps); TicketSyncService drives the
        #     sync state machine. Both carry real cross-thread state — the highest-value
        #     TSan surface. cpr-free closure: TicketSyncService classifies transport errors
        #     by the structured TrackerError kind (cpr-free), so no TU here pulls
        #     <cpr/cpr.h>. Tests construct via header-only fakes
        #     (FakeTicketSyncDeps / FakeTrackerClient / FakeSyncCache) — no SQLite, no HTTP.
        Core/GridLiveContext.test.cpp
        # GridContextFieldCatalog's copy-on-write AvailableFields: readers snapshot under the catalog
        # mutex and iterate lock-free while a writer swaps generations. Header-only (GridLiveContext.h).
        Core/AppControllerFieldCatalogLock.test.cpp
        Core/TicketSyncService.test.cpp
        # Panes that ask for one Linear account at the same time, and syncs that wait for the answer.
        Core/TrackerAccountService.test.cpp
        Core/HeldRowSend.test.cpp
        Core/JiraBackendInstancesPure.test.cpp
        Core/CacheBackendKeyPure.test.cpp
        # TestEnvGuard extras persist. Same lane as ConfigSaveConcurrency already
        # in this subset. Bucket-E is UI-only; Linux ninja-test-linux needs this.
        Core/JiraBackendInstancesPersist.test.cpp
        Core/TrackerBackendFactoryConfig.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/GridLiveContext.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/TicketSyncService.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/HeldRowSend.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/TrackerAccountService.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerHttpPure.cpp"
        # parent-issue-hierarchy: TicketSyncService.cpp + IssueDraft.cpp resolve
        # ParentHierarchyPure::ParentKeyOf (missing-parent fetch) — pure, ImGui-free.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/ParentHierarchyPure.cpp"
        # RedactHttpBodyForLog (TrackerHttpPure.cpp, above) delegates to the cpr-free AI-side
        # redactor — link its TU so the connectivity-banner scrub resolves in this target.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AiErrorRedact.cpp"
        # --- EditMetaCacheService (AppController god-object decomposition Phase 1): per-issue +
        #     per-(project, issue type) scope editmeta cache (editMetaMutex_) loaded from BOTH the UI thread and
        #     the background warm worker — a genuine cross-thread mutex, highest-value TSan
        #     surface. EditMetaCacheConcurrent.test runs the warm worker on a real std::thread
        #     against a concurrent CanEditFieldForIssue reader (sibling of TicketSyncService
        #     above). Service .cpp pulls GridLiveContext / ConfigManager / TrackerFieldValueUtils
        #     / TrackerFieldValueParser (all already linked above) + ProjectResolver
        #     (ExtractIssueKeyPrefix) — add ProjectResolver here for the TSan-target closure
        #     (it is in the SmatchetTests block but not this one). cpr/ImGui/SQLite-free; tests
        #     construct via header-only fakes (FakeEditMetaDeps / FakeTrackerClient).
        Core/EditMetaCacheService.test.cpp
        Core/EditMetaScopePure.test.cpp
        Core/EditMetaCacheConcurrent.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/EditMetaCacheService.cpp"
        # --- FieldEditPipelineService (AppController god-object decomposition Phase 2): the
        #     field-edit network pipeline. Holds NO long-lived mutex (call-frame-scoped ctx), so
        #     it is TSan-neutral, but its .cpp calls EditMetaCacheService (above) on the same
        #     thread + the audit pair (linked below for OfflineQueueService) — include it here so
        #     the service-test TU links in the TSan rig too. cpr/ImGui/SQLite-free (header-only
        #     FakeFieldEditDeps / FakeEditMetaDeps / FakeTrackerClient).
        Core/FieldEditPipelineService.test.cpp
        Core/FieldEditBulkCommit.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/FieldEditPipelineService.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/FieldEditBulkCommit.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/IssueTransitionsCacheService.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/LearnedWorkflowPure.cpp"
        # Offline lookups (offline-first S11): EditMetaCacheService saves per-type permissions
        # (LookupPayloadsPure); the component cache service + its option codec; the saved project
        # list behind the project picker (S12).
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LookupPayloadsPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/FieldOptionsJsonPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/ProjectComponentsCacheService.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LabelListCacheService.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/ProjectListLookup.cpp"
        # Which configured Jira site has which project, for bare issue keys (work item 02, design C10).
        "${CMAKE_SOURCE_DIR}/Source/Core/src/KnownJiraProjects.cpp"
        # The attachment disk cache (offline-first S13): its pure rules and the file store.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/AttachmentCachePure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/AttachmentDiskCache.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AttachmentUncachedStore.cpp"
        # The attachment staging store (input-ux-w3-attachments-drop-paste S2): its POSIX no-follow branches.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AttachmentStagingPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AttachmentStagingStore.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AttachmentStagingTickets.cpp"
        # --- ConnectivityMonitorService (AppController god-object decomposition Phase 3): the
        #     tracker connectivity-probe FSM. UI-thread-only by contract (no mutex) but it owns the
        #     ONE cross-thread handle in the service — the std::async reachability probe future.
        #     Include it here so the probe-future handoff (launch on one thread, get() on the FSM
        #     thread) is TSan-instrumented. .cpp pulls ConfigManager / TrackerHttpUtils (already
        #     linked above) + ITrackerConnectivity (header-only). cpr/ImGui/SQLite-free (header-only
        #     FakeConnectivityDeps / FakeTrackerClient).
        Core/ConnectivityMonitorService.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/ConnectivityMonitorService.cpp"
        # LuaScriptLibraryService (AppController decomposition): the sol-free Lua script-file + consent
        # cluster behind ILuaScriptLibraryDeps, driven by a header-only fake against an isolated config.
        Core/LuaScriptLibraryService.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/LuaScriptLibraryService.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/ProjectResolver.cpp"
        # ConfigManager closure (split across 4 TUs). TicketSyncService calls
        # ConfigManager::Load / LoadViewsOrBootstrap / NormalizeViewsBackendKey, which
        # reach across the split — link the TUs that own those symbols + ToolbarConfig
        # (ConfigManager.cpp references ToolbarConfig::). All headless-Linux-clean
        # (wincrypt is _WIN32-guarded; whisper/lua feature guards have OFF branches).
        # Header-bound config strings: CR/LF/NUL strip, shared by Save and WriteConfigJson (pure; ConfigManager
        # closure is linked here), so the persist-time coverage test runs on the Linux subset too.
        Core/ConfigStringSanitize.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager.cpp"
        # ConfigManager god-file split (god-file-splits plan): Save/Load/Secret bodies delegate
        # across these companion TUs via config_detail (the spine holds the field tables).
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Save.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Load.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/JiraBackendInstancesPure.cpp"
        # CommandRegistry lookup vs registration race: FindLocked (UI thread) against Register
        # (a worker); FuzzyMatch + Command join for the registry's alias/fuzzy and result helpers.
        Core/CommandRegistryConcurrency.test.cpp
        Core/CommandRegistryArgCoercion.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/CommandRegistry.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/FuzzyMatch.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Command.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/CacheBackendKeyPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Secrets.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_LinearAccounts.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_FileTransaction.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_OtherInstance.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_JiraSites.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/SecureRandom.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Overrides.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_PathUtils.cpp"
        # C5 — ScopedFileLock moved out of ConfigManager_PathUtils.cpp into the layer-0
        # FileIo module; both the Config writers and BackendAuditTrail resolve it here.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/FileIo.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Views.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Reload.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/SavedViewsSession.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Panes.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ToolbarConfig.cpp"
        # ConfigManager's deeper closure: Load() round-trips the keybindings block
        # (KeybindingsConfig::Defaults/SetBindingHotkey/FindBindingIndex + its
        # to_json/from_json), and ConfigManager_Views/_PathUtils guard disk writes
        # with UiThreadAffinity::WarnIfOnUiThread. Both are cpr/ImGui/GL-free.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/KeybindingsConfig.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/UiThreadAffinity.cpp"
        # OfflineQueueService / FieldEditPipelineService now localize their cache-unavailable
        # user messages (SmatchetLocalization::T). The localization TU is cpr/ImGui-free and
        # its own closure (ConfigManager split + Logger + nlohmann) is already linked above.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/SmatchetLocalization.cpp"
        # TicketSyncService.test scripts its backend through the header-only
        # ScriptedTrackerBackendFactory, whose impl lives in JiraFakeTrackerFixture
        # (builds a header-only FakeTrackerClient — no real JiraClient, no cpr). The
        # fixture maps fixture JSON via JiraIssueMappingPure (pure mapper, cpr-free).
        support/JiraFakeTrackerFixture.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraIssueMappingPure.cpp"
        # JiraIssueMappingPure fans into the field-value parser: it calls
        # JsonGetStringIfString / ParseComments / ParseChangelog / NormalizeTrackerFieldValue
        # / FormatWorkDurationFromSeconds / FormatTrackerTimetrackingDisplay — all defined in
        # TrackerFieldValueParser.cpp and its _Options / _CommentsAdf / _Changelog / _Duration
        # companion TUs, which in turn call TrackerFieldValueUtils helpers
        # (option-resolve + duration/comment template load via ConfigManager, already linked).
        # All these TUs (and the private _detail.h) are cpr/ImGui/GL-free (includes: parser.h + Utils.h + Logger + StringUtil +
        # ConfigManager + std only).
        # The parser's own suites (the split pins): ImGui-free, closure linked here.
        Core/TrackerFieldValueParser.test.cpp
        Core/TrackerFieldValueParser.extended.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParser.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParser_Options.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParser_CommentsAdf.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParser_Changelog.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParser_Duration.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueUtils.cpp"
        # ParseComments now delegates through the shared Comments-tooltip pipeline:
        # MapJiraIssueComments (JiraCommentMappingPure, which needs ParseIso8601ToUnixSec
        # from GitHubClientHelpers) + FormatCommentBlob (CommentBlobFormatPure). All three
        # are pure cpr/ImGui/GL-free TUs. The formatter + Jira-mapper doctests ride along so
        # the linux-container subset lane covers the Comments-tooltip pipeline directly.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraCommentMappingPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubClientHelpers.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/CommentBlobFormatPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/CommentHtmlPure.cpp"
        Core/CommentBlobFormatPure.test.cpp
        Core/CommentHtmlPure.test.cpp
        Core/PublishedSnapshot.test.cpp
        Core/SerialTaskQueue.test.cpp
        Core/LaunchClaim.test.cpp
        Core/StringUtilTrim.test.cpp
        Core/TrackerIssueExistsProbe.test.cpp
        Core/Tracker2xxErrorGuard.test.cpp
        Core/BulkImportStatusPure.test.cpp
        Core/TrackerFieldDisplayTextPure.test.cpp
        Core/TrackerFieldPayloadPure.test.cpp
        # Quality Pillar 6 comments (offline-first S7): sync carry-forward of the saved thread and
        # the comments-modal seed pick (header-only; the thread codec is CommentBlobFormatPure).
        Core/LazyEnrichmentCarryForwardPure.test.cpp
        Core/SmatchetCommentsModalSeedPure.test.cpp
        # Quality Pillar 6 status combo (offline-first S5): learned-workflow key/JSON, option pick,
        # and the transitions service on fakes (IssueTransitionsCacheService.cpp +
        # LearnedWorkflowPure.cpp are linked with the field-edit pipeline above).
        Core/LearnedWorkflowPure.test.cpp
        Core/StatusComboOptionsPure.test.cpp
        Core/IssueTransitionsCacheService.test.cpp
        Core/OfflineFirstPure.test.cpp
        Core/DraftStore.test.cpp
        Core/KeyedLookupCache.test.cpp
        Core/CatalogOfflinePolicyPure.test.cpp
        # Quality Pillar 6 lookups (offline-first S11): option / roster / permission payloads and the
        # per-project component cache on fakes; the saved project list (S12).
        Core/FieldOptionsJsonPure.test.cpp
        Core/LookupPayloadsPure.test.cpp
        Core/ProjectComponentsCacheService.test.cpp
        Core/LabelListCacheService.test.cpp
        Core/ProjectListLookup.test.cpp
        Core/KnownJiraProjects.test.cpp
        # Which saved lookup rows are served, and which are kept (header-only).
        Core/LookupFreshnessPure.test.cpp
        # The attachment disk cache (S13) and the shared download body cap.
        Core/AttachmentCachePure.test.cpp
        Core/AttachmentOpenPolicyPure.test.cpp
        Core/AttachmentDiskCache.test.cpp
        Core/AttachmentStagingPure.test.cpp
        Core/AttachmentStagingStore.test.cpp
        Core/AttachmentStagingTickets.test.cpp
        Core/CappedBodyAccumulator.test.cpp
        # The cold-start timeline marks (set once, ordered spans, missing marks); a cross-thread race case runs here.
        Core/StartupTimeline.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/StartupTimeline.cpp"
        # The reader's default change / membership fetches keep the backend's error kind (S13).
        Core/TrackerIssueReaderDefaults.test.cpp
        # ITrackerIssueMutations::UpdateField's default body (header-only interface, local fake).
        Core/TrackerIssueMutationsDefaults.test.cpp
        Core/JiraCommentMappingPure.test.cpp
        Core/JiraIssueMappingPure.test.cpp
        # DRY consolidation (#2178) — pins the shared TimeNowPure clocks, the one
        # Jira duration-id list behind IsTimeDurationField, IsSprintField's two
        # trigger conditions, and UiPerfRowsToJson's seven-field contract.
        Core/TimeNowPure.test.cpp
        # --- Offline-queue replay + config-save concurrency (debt P2 TSan-subset-expand,
        #     #1339 follow-up). OfflineQueueService drains PendingCreate / PendingFieldEdit
        #     on the sync/reconnect thread while a live backend swap can land mid-replay
        #     (ADR-0012 atomic Backend slot — same race family as GridLiveContext above);
        #     ConfigSaveWorker persists config off the UI thread (std::thread + mutex/cv).
        #     Both are real ThreadSanitizer surfaces. All TUs cpr/ImGui/GL-free; the only new
        #     ThirdParty link is md4c (pure stateless C Markdown parser — no threads).
        Core/OfflineQueueServiceRuntime.test.cpp
        Core/OfflineQueueRowActions.test.cpp
        Core/IssueCreatePipelineIntegration.test.cpp
        Core/TrackerPostTimeoutClassify.test.cpp
        Core/PendingActionQueueService.test.cpp
        Core/QueuedRowDiscards.test.cpp
        Core/ReplayReachability.test.cpp
        Core/ReplaySchedule.test.cpp
        Core/PendingActionPolicyPure.test.cpp
        Core/PendingActionSubmitAsync.test.cpp
        Core/AnnotateContextCommentPure.test.cpp
        Core/OfflineQueueTwoBackendReplay.test.cpp
        Core/OfflineQueueBackendSwap.test.cpp
        Core/ConfigSaveConcurrency.test.cpp
        Core/ConfigUnreadableFile.test.cpp
        # Overrides stay out of the settings file, a key that cannot be decrypted stays in it (#3073, #2953).
        Core/ConfigStoredSecret.test.cpp
        Core/ConfigFileLocks.test.cpp
        Core/ConfigOtherInstance.test.cpp
        Core/ViewsOtherInstance.test.cpp
        Core/ConfigStoredValuesKept.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/OfflineQueueService.cpp"
        # Pending-action queue (Pillar 6 offline comments): service + its pure policy.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/PendingActionQueueService.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/QueuedRowDiscards.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/PendingActionPolicyPure.cpp"
        # HeldRowSend.cpp asks for the team a held Linear create would go to (ResolveCreateTarget).
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearMutationPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearMentionPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/AnnotateContextCommentPure.cpp"
        # OfflineQueueService link closure: the audit pair (BackendAuditTrail +
        # FieldEditAuditSource), 3-way rich-text merge (TextMerge), markdown<->ADF/HTML for
        # field-edit replay (MarkdownConvert -> md4c), and create-replay through the live
        # pipeline (IssueCreatePipeline + Helpers + TrackerFieldPayload[Pure]). IssueDraft.cpp
        # already linked above; the offline-queue conflict/replay policies are header-only.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/BackendAuditTrail.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/FieldEditAuditSource.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/TextMerge.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/MarkdownConvert.cpp"
        # MarkdownConvert god-file split (god-file-splits plan): the spine above
        # delegates to md_detail:: engines defined in these companion TUs.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/MarkdownToAdf.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/MarkdownToHtml.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AdfToMarkdown.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/MarkdownLostFormatting.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/IssueCreatePipeline.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/IssueCreatePipelineHelpers.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldPayload.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldDisplayTextPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldPayloadPure.cpp"
        # TrackerFieldPayloadPure date<->API formatting: the pure half of CompactDateFormat
        # (TryParseJiraDateTime / FormatJiraDateOrDateTimeForApi), split out of the ImGui-bound
        # CompactDateFormat.cpp so it links here without dragging <imgui.h>.
        "${CMAKE_SOURCE_DIR}/Source/Core/src/CompactDateFormatPure.cpp"
        # ConfigSaveConcurrency closure: ConfigSaveWorker (ConfigManager.cpp already linked).
        "${CMAKE_SOURCE_DIR}/Source/Core/src/ConfigSaveWorker.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Views.cpp"
        # The orphaned config temp sweep the worker runs at start, and its suite (real files in a temp dir).
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigTempSweep.cpp"
        Core/ConfigTempSweep.test.cpp
        # Recent-picks store (ImGui-free; hands its saves to ConfigSaveWorker above). In this rig
        # because it is the mutation-smoke oracle: the RECENTS-01-cap mutant is killed here.
        Core/RecentSelections.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/RecentSelections.cpp"
        # --- AiAssistant streaming hand-off (slice 2c — tsan-imgui-linked-target.md). After slices
        #     2a/2b, AiAssistantController is g_ui-/ImGui-free (depends on MainThreadDispatcher +
        #     IAiAssistantUiState only), so its worker→PostToMainThread→Drain hand-off + internal
        #     cancel/state machine link here — the playbook's "AI streaming cancel/submit race".
        #     cpr edge broken by tests/support/FakeAiClientFactory.cpp (the real AiClientFactory →
        #     Anthropic/OpenAi/Ollama clients → cpr is NOT linked); the test injects StubAiClient via
        #     SetTestOverride + a FakeAiAssistantUiState. The closure (AiContextBuilder/AgentsMdLoader/
        #     AiEndpointPolicy/AiEndpointSanitize/AiChatTimestamp/SmatchetChatPersistWorker)
        #     is cpr/ImGui-free; BackendAuditTrail + ConfigManager already linked above. Needs
        #     SMATCHET_WITH_AI (target-wide below — ConfigManager carries one AI-gated field).
        Core/AiAssistantStreamHandoff.test.cpp
        # The StubAiClient's own cancel contract (a worker thread streams while the test
        # thread flips the AiCancelToken) — header-only stub, no extra .cpp source.
        Core/StubAiClientCancel.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AiAssistantController.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AiContextBuilder.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AgentsMdLoader.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AiEndpointPolicy.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AiEndpointSanitize.cpp"
        # AiAssistantController now resolves its per-turn AiClientConfig through the
        # shared AiRequestBuilder seam (also consumed by the debug ai.* commands).
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AiRequestBuilder.cpp"
        # Gap map Tier 1 #8 — pre-network probe plan (no threads; Linux-runnable so the
        # container sessions doing this work can validate locally).
        Core/AiPrefsTestConnectionPure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AiPrefsTestConnectionPure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/AiChatTimestamp.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/SmatchetChatPersistWorker.cpp"
        # The worker's cache swap / null-cache retry / Stop cases race the worker thread against
        # the test thread's atomic_store of the cache, so they run here under TSan too. Needs only
        # LocalCacheManager (linked above) and the header-only MainThreadDispatcher.
        Core/SmatchetChatPersistWorker.test.cpp
        "${CMAKE_SOURCE_DIR}/tests/support/FakeAiClientFactory.cpp"
        # Shared AI-client wire plumbing (JoinUrl / ResolveBaseUrlOr / chat messages build).
        # Header-only (Source/Core/include/AiWirePure.h); no extra .cpp source.
        Core/AiWirePure.test.cpp
        # Loose JSON int coercion behind the Jira catalog / board / sprint parsers, incl. the
        # out-of-range-float regression fuzz_jira_field_catalog found. Header-only.
        Core/JsonParseUtil.test.cpp
        # The project a grid pane's own field catalog is scoped to (PaneCatalogScopePure.h, header-only) over
        # the JQL project-scope parser it delegates to. ImGui-free, no threads.
        Core/PaneCatalogScopePure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JqlProjectScope.cpp"
        # User-texture destroy state machine (Persistence/UserTextureDestroyPolicy.h) — header-only,
        # ImGui-free, no threads; walks the policy against simulated GL3 / DX12 destroy gates.
        Core/UserTextureDestroyPolicy.test.cpp
        # DX12 SRV heap budget vs the icon cache cap (Persistence/SrvHeapBudgetPure.h) — header-only, ImGui-free.
        Core/SrvHeapBudgetPure.test.cpp
        # How long the standalone DX12 renderer waits for the GPU (Source/Standalone/Dx12GpuWaitPure.h) — header-only.
        Core/Dx12GpuWaitPure.test.cpp
        # Binary atomic-write primitive + temp-sibling rule + streaming byte compare (FileIo.cpp, linked
        # above for ScopedFileLock). Real files in a private temp dir; the POSIX cases pin 0600 and the
        # exclusive no-follow temp.
        Core/FileIoAtomicWrite.test.cpp
        # ConfigManager::AtomicWriteTextFile (ConfigManager_PathUtils.cpp, linked above) now delegates to
        # FileIo; its 0600 / no-follow / no-stray-temp suite runs on the Linux lane too.
        Core/ConfigAtomicWriteSecurity.test.cpp
        # FieldCatalogCache persists through AtomicWriteTextFile; its write-failure cases squat on the unique
        # temp names (FileIo.h), so they run on the Linux lane too.
        Core/FieldCatalogCacheIndex.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/FieldCatalogCache.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneFieldCatalogPure.cpp" # upgrades a saved Plane list
        # Field-icon pipeline: SHA-256 cache names + shape predicates (the _detail TU is ImGui/cpr-free) and the
        # worker-side disk cache driven by a fake fetch and decoder.
        Core/SmatchetFieldIconRender_detail.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetFieldIconRender_detail.cpp"
        Core/SmatchetFieldIconDiskCache.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetFieldIconDiskCache.cpp"
        # Pure prune / revalidation rules of the icon cache directory.
        Core/SmatchetFieldIconPrunePure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetFieldIconPrunePure.cpp"
        # Uncached attachment copies: <user data>/cache/attachment_tmp, owner-only, swept after a day.
        Core/AttachmentUncachedStore.test.cpp
        # Pure cache-eviction policy (CacheOverCap, SweepDue, EraseUnusedSince) — header-only.
        Core/CacheEvictionPolicy.test.cpp
        # Clipboard attachments (input-ux-w3-attachments-drop-paste S4): the DIB / PNG / CF_HDROP parsers, and
        # the platform source's non-Windows stub branch, which must compile on Linux (its test file is
        # Windows-only and empty here).
        Core/ClipboardImagePure.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/ClipboardImagePure.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/ImageDimensionsPure.cpp"
        Core/Win32ClipboardAttachments.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Win32ClipboardAttachments.cpp"
        # The new-issue row's draft as it is sent (Ui/NewIssueDraftPure.h) — header-only.
        Core/NewIssueDraftPure.test.cpp
    )
    target_include_directories(SmatchetTsanTests PRIVATE
        _helpers
        "${CMAKE_SOURCE_DIR}/Source/Core/include"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Tracker"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Sync"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Persistence"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Config"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Ui"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Privacy"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Types"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Config"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync"
        "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui" # SmatchetPreferencesUi_detail.h (private header, inline helpers)
        "${CMAKE_SOURCE_DIR}/tests/support"
    )
    target_compile_definitions(SmatchetTsanTests PRIVATE
        "SMATCHET_TESTS_REPO_ROOT=\"${CMAKE_SOURCE_DIR}\""
        # slice 2c: AiAssistantController + its closure are #if defined(SMATCHET_WITH_AI). Target-wide
        # (NOT per-source): ConfigManager carries one AI-gated field, so a per-source flag would
        # ODR-mismatch its struct layout against the other TUs that include ConfigManager.h.
        SMATCHET_WITH_AI=1)
    target_link_libraries(SmatchetTsanTests PRIVATE
        doctest::doctest
        nlohmann_json::nlohmann_json
        SQLiteCpp
        ghc_filesystem
        # md4c — MarkdownConvert (offline field-edit replay md<->ADF/HTML). Pure stateless
        # C parser; its PUBLIC include dir propagates md4c.h. No threads (TSan-neutral).
        md4c
    )
    target_compile_features(SmatchetTsanTests PRIVATE cxx_std_14)
    smatchet_apply_test_warnings(SmatchetTsanTests)
    smatchet_apply_sanitizers(SmatchetTsanTests)
    add_test(NAME smatchet_tsan_tests COMMAND SmatchetTsanTests)
    # Skip the full SmatchetTests rig below (ImGuiLib-linked).
    return()
endif()

# Per-unit linkage: each test target lists the specific Core/*.cpp files
# it exercises. No production target links test code. Refactor to a SmatchetCore
# static lib only if per-test link lists grow unwieldy.
add_executable(SmatchetTests
    test_main.cpp
    # build-quality-velocity-hardening #21 — project-local Optional<T>/Result<T,E>
    # value types (C++14 bans std::optional/std::variant). Header-only
    # (Source/Core/include/SmatchetResult.h); no production .cpp to link.
    Core/SmatchetResult.test.cpp
    # close-gate-gaps Slice 1a — low-layer UI-thread registry behind the Pillar-2
    # blocking-wrapper gate. Depends only on Logger (already linked below).
    Core/UiThreadAffinity.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/UiThreadAffinity.cpp"
    Core/AnnotateAnalysisConfig.test.cpp
    Core/AnnotateLocalization.test.cpp
    # savediscard-locales — pin the 5 Assistant Save/Discard prefs keys so a key
    # typo (key resolves to English fallback under fr-FR) can't regress.
    # SmatchetLocalization.cpp already linked below.
    Core/PrefsAssistantLocalization.test.cpp
    # about-selectable-values — pin the About modal's chrome strings. They reach the
    # table through implicit source-string keying (TranslateSource), so a retyped
    # button label would silently drop to English with nothing else noticing; the
    # right-click menu items have no other call site in the repo. Also pins the
    # retired about.check_updates key as absent, and the distinct Help/Preferences
    # "Check for Updates" literals as still present.
    Core/AboutLocalization.test.cpp
    # user-facing-text-i18n-sweep — pin a sample of the keys added for literals that
    # previously bypassed the lookup (toasts, palette, toolbar editor, mobile shell).
    Core/I18nSweepLocalization.test.cpp
    Core/LocalizationCoverage.test.cpp
    # #2591 - the local-database repair/recreate report strings, the sync toast and the Preferences > General
    # strings that stayed English under fr-FR (Sync/CacheRecreateReportText.h; SmatchetLocalization.cpp linked below).
    Core/CacheRebuildReportLocalization.test.cpp
    # #2633 - every "Preferences > Category > Section" path in a Source/ string literal names a page the
    # Preferences window renders (reads Ui/PreferencesSchema.cpp as text; SMATCHET_TESTS_REPO_ROOT below).
    Core/PreferencesPathHints.test.cpp
    # Source scan: g_ui is declared once, in SmatchetUiSession.h.
    Core/UiSessionDeclaration.test.cpp
    # #2671 - no u8 literal in Source/ holds a \x or octal escape >= 0x80 (MSVC re-encodes it as a code point); the
    # French recording labels are the exact bytes. Shares tests/_helpers/source_literal_scan.h with the test above.
    Core/U8HexEscapeGuard.test.cpp
    # localization-format-guard — the printf conversion-specifier guard (extracted
    # into the header-only smatchet::l10n unit) that stops a Locales/<lang>.json
    # override from smuggling extra/%n specifiers into vsnprintf (SECURITY_AUDIT #1).
    # Header-only closure — no extra .cpp link (the header pulls only std).
    Core/LocalizationFormatGuard.test.cpp
    Core/ConfigSaveConcurrency.test.cpp
    Core/ConfigUnreadableFile.test.cpp
    Core/ConfigStoredSecret.test.cpp
    Core/ConfigFileLocks.test.cpp
    Core/ConfigOtherInstance.test.cpp
    Core/ConfigStoredValuesKept.test.cpp
    Core/LinearAccountSettings.test.cpp
    Core/HeldRowSend.test.cpp
    Core/TrackerAccountService.test.cpp
    Core/MainThreadDispatcherDrain.test.cpp
    Core/StringSinkList.test.cpp
    Core/CacheEvictionPolicy.test.cpp
    # SECURITY_AUDIT_2026-06-13 synthesis #9 — pure pre-decode dimension/pixel-budget gate behind
    # SmatchetImageTextureCache's stbi_info pre-check. Header-only
    # (Source/Core/include/Persistence/IconDimensionsPolicy.h); no production .cpp to link.
    Core/IconDimensionsPolicy.test.cpp
    # User-texture destroy state machine (UserTextureDestroyPolicy.h): header-only and ImGui-free,
    # also in the Linux subset above.
    Core/UserTextureDestroyPolicy.test.cpp
    # DX12 SRV heap budget (SrvHeapBudgetPure.h): header-only, also in the Linux subset.
    Core/SrvHeapBudgetPure.test.cpp
    # DX12 GPU waits with a limit (Source/Standalone/Dx12GpuWaitPure.h): header-only, also in the Linux subset.
    Core/Dx12GpuWaitPure.test.cpp
    # mobile P1.4 — pure area-average RGBA32 downscale behind the non-Windows attachment-thumbnail
    # decode arm (stb_image cannot decode-scale; WIC does on Windows). Header-only
    # (Source/Core/include/Ui/RgbaDownscalePure.h); no production .cpp to link.
    Core/RgbaDownscalePure.test.cpp
    # multi-grid-tabs.md Slice 5a (plan item 21) — pure hidden-pane LRU eviction decision
    # (least-recently-visible first; visible + busy-sync never evicted). Header-only policy.
    Core/GridPaneEvictionPolicy.test.cpp
    Core/GridPaneRows.test.cpp
    # pane-stale-delete-collision — pure keep-set roster filter shared by TicketSyncService's
    # session convergence and AppController's namespace-wide refresh. Header-only.
    Core/TicketRosterFilterPure.test.cpp
    # issues #2049 / #2050 / #2063 — the per-pane owned-ticket-id store extracted out of
    # AppController (absent vs tombstoned recorded set, retirement keyed by pane id across every
    # backend key, atomic single-id admit). Header-only
    # (Source/Core/include/Sync/PaneOwnedTicketIdStore.h); no production .cpp to link.
    Core/PaneOwnedTicketIdStore.test.cpp
    # cache-hardening RP-4 — the saved owned id set's payload codec (strict shape, 4 MiB cap). Header-only
    # (Source/Core/include/Sync/PaneOwnedIdsPayloadPure.h).
    Core/PaneOwnedIdsPayloadPure.test.cpp
    Core/PaneQueryPure.test.cpp
    Core/LuaFieldCacheKeyPure.test.cpp
    # issue #1457 — gridContexts_ map-structure race (worker snapshot-find vs UI
    # retire-erase / emplace). Seam-level fixture; header-only, also in SmatchetTsanTests.
    Core/GridContextsMapRace1457.test.cpp
    Core/MemoryTelemetry.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/MemoryTelemetry.cpp"
    # perf-p99-emitter — pure ring-buffer + percentile seam behind UiPerfMonitor's
    # snapshot-time p99Ms row field (Pillar-1 p99 ceiling). Header-only
    # (Source/Core/include/PerfSampleRing.h); no production .cpp to link.
    Core/PerfSampleRing.test.cpp
    # Warmup-frame exclusion (tooling.md p99-gate-warmup-frame-exclusion, PR #963):
    # the Record/Reset/GetLastFrameRows(true) seam the runner's post-warmup
    # UiPerfMonitor::Reset() drives — cold-start spikes dropped, a real
    # steady-state regression still trips the ceiling. Links UiPerfMonitor.cpp
    # (already in the SmatchetTests source list below).
    Core/UiPerfMonitorWarmup.test.cpp
    # Worker-thread exception firewall (issue #1081 / PR #1080) — pure containment helper
    # behind AppController::LaunchBackgroundTask (Pillar-3 never-crash). Header-only
    # (Source/Core/include/BackgroundTaskFirewall.h); no production .cpp to link.
    Core/BackgroundTaskFirewall.test.cpp
    Core/BackgroundWorkerReap.test.cpp
    # WS-A cooperative future cancellation (#734/#1150) — pure coverage of the
    # CancelToken shared atomic flag + CancellableFutureSet owner helper
    # (signal-all-cancel, non-blocking abandon, teardown join). Header-only
    # (Source/Core/include/CancelToken.h); no production .cpp to link.
    Core/CancelToken.test.cpp
    # WS-A bucket-E (#734): bulk-import futures-clear must not block the UI frame for
    # the still-running create workers' duration. Header-only (CancelToken.h) re-creation
    # of the BulkImportAbandonFutures(d) signal-then-abandon path against slow std::futures.
    Core/BulkImportAbandonNonBlocking.test.cpp
    # WS-A ASan #1150 repro (Pillar-3): the SmatchetUserInfoUi activity-worker UAF shape —
    # a worker holding a raw controller pointer + cancel token, torn down mid-scan. Asserts
    # UAF-clean + fast (signal-then-join) teardown. Header-only (CancelToken.h).
    Core/UserInfoActivityCancelUaf.test.cpp
    # What the User Info window does with a finished, failed, cancelled or outdated activity load. Header-only.
    Core/UserActivityPayload.test.cpp
    Core/JqlProjectScope.test.cpp
    # Per-project Jira component dropdowns (PR #672) — pure coverage of issue-key-prefix
    # extraction, distinct-project collection, and per-project option-map lookup.
    # ProjectResolver.cpp depends only on the header-only ITrackerConnectivity interface
    # (no cpr/sqlite), safe in the doctest rig.
    Core/ProjectComponentResolution.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/ProjectResolver.cpp"
    Core/TextMerge.test.cpp
    Core/CachedTicketFieldValueRef.test.cpp
    Core/JsonParseUtil.test.cpp
    Core/TrackerFieldValueParser.test.cpp
    Core/TrackerFieldValueParser.extended.test.cpp
    Core/TrackerFieldValueUtils.test.cpp
    # DRY consolidation (#2178) — shared TimeNowPure clocks, the delegated Jira
    # duration-id list, IsSprintField, and the UiPerfRowsToJson field contract.
    Core/TimeNowPure.test.cpp
    # security H3 + E1 — shared JQL string-literal escape (tracker_jql::QuoteLiteral) used by
    # BuildJqlUserInsert / BuildKeyInJql / BuildActivityDiscoveryJql. Pure string helper,
    # no cpr/sqlite — safe in the doctest rig.
    Core/JqlEscape.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JqlEscape.cpp"
    # Work item 02 (Jira link gesture) — which dropped / pasted strings are a Jira link, which
    # host may be offered the saved account, which site one gesture opens, and the caps.
    Core/JiraLinkGesturePure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/HttpsAuthorityPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraLinkGesturePure.cpp"
    # Work item 02 — the link gesture's session data, first-fetch resolution, site table and text slot
    # (Ui/LinkGestureSession.h, Ui/SmatchetLinkGesture.h).
    Core/LinkGestureSession.test.cpp
    Core/LinkGestureTrackers.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetLinkGestureTrackers.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetLinkGestureDrop.cpp"
    # JQL search result guards (Pillar 3 — never crash, Pillar 5 — DRY memory protection).
    # Guard constant verification + memory-exhaustion prevention checks across all backends.
    # Header-only (constants, no production .cpp needed).
    Core/JqlSearchGuards.test.cpp
    # dedup-tracker-query-and-ai-client-clones cluster A — backend-agnostic query-suggest
    # helpers extracted from JqlSuggestEngine.cpp + PlaneQuerySuggestEngine.cpp. The reparam
    # to const std::vector<TrackerField>& (away from AppController) makes the field-catalog
    # helpers bucket-A-testable; the TU pulls only StringUtil (header-inline) + TrackerFieldSchema.
    Core/TrackerQuerySuggestCommon.test.cpp
    # The per-frame reuse of the suggestion list (#2965); header-only.
    Core/QuerySuggestMemo.test.cpp
    # Which web address a double-click on an issue key opens (#2956); header-only.
    Core/IssueWebAddress.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerQuerySuggestCommon.cpp"
    # Fix C of jira-components-multiselect (PR #672) — scoped catalog save→load round-trip
    # asserting `components.AllowedValueOptions` survive under the project-scoped cache key
    # (and that the unscoped key never sees them). FieldCatalogCache.cpp needs no
    # cpr/sqlite, and what it does need is linked here, so it is safe in the doctest rig.
    Core/FieldCatalogCacheScopedRoundTrip.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/FieldCatalogCache.cpp"
    # The snapshot index (recently used list, Forget, LRU cap) survives a reload.
    Core/FieldCatalogCacheIndex.test.cpp
    Core/OfflineQueueReplayPolicy.test.cpp
    # Pure filter/key/label helpers extracted from SmatchetProjectPicker::Draw. The _detail TU
    # depends only on StringUtil (header-inline) + plain struct headers — no ImGui, no AppController.
    Core/ProjectPickerFilter.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetProjectPicker_detail.cpp"
    # Pure chip-fade + right-cluster width helpers extracted from DrawGridHeaderToolbar. The
    # _detail TU depends on nothing but <algorithm> — no ImGui, no AppController.
    Core/GridHeaderToolbarLayout.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetGridHeaderUi_detail.cpp"
    # Gap-map Tier 5 — priority-icon resolution core extracted from SmatchetFieldIconRender.cpp:
    # tracker-supplied priority-JSON parse, slug normalisation, and the audit-#14 same-origin
    # iconUrl confinement. The _detail TU pulls StringUtil/JsonParseUtil/nlohmann only.
    Core/SmatchetFieldIconRender_detail.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetFieldIconRender_detail.cpp"
    # FI-5 — worker-side field-icon disk cache (fake fetch + decoder; also in the Linux subset).
    Core/SmatchetFieldIconDiskCache.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetFieldIconDiskCache.cpp"
    # FI-6 — prune / revalidation planning for the icon cache directory (also in the Linux subset).
    Core/SmatchetFieldIconPrunePure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetFieldIconPrunePure.cpp"
    # Pure cached-project filter extracted from DrawJqlQueryEditorEmbedded's project pill. The
    # _detail TU reads only CachedProjectEntry struct fields — no ImGui, no FieldCatalogCache call.
    Core/JqlProjectPillFilter.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetJqlProjectPill_detail.cpp"
    # Pure log-line formatting / clipboard-join helpers extracted from SmatchetUI::drawLogWindow.
    # The _detail TU depends only on Logger.h types (header-only enum + struct) — no ImGui.
    Core/LogViewLines.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetLog_detail.cpp"
    # Pure option-filter + catalog-dropdown predicates extracted from RenderNewIssueDraftRow. The
    # _detail TU depends only on StringUtil (header-inline) + TrackerFieldSchema — no ImGui.
    Core/NewIssueDraftFieldDecision.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetNewIssueDraftUi_detail.cpp"
    # Pure date-format index<->option helpers lifted out of
    # DrawLocalAndAppearancePreferencesTabs during its function-size decomposition.
    # SmatchetPreferencesUi_detail.h defines them `inline` and only forward-declares
    # UI classes — no ImGui, no AppController — so the rig needs no extra .cpp link.
    Core/PreferencesDateFormatIndex.test.cpp
    # #2133 — MCP half of the Preferences close gate; same header-inline predicate family
    # (McpPrefsFieldsDiffer next to AssistantAiFieldsDiffer), no extra .cpp link.
    Core/PreferencesMcpCloseGuard.test.cpp
    # dual-ui-mode batch — pure inline string/scale converters for the UI
    # layout-mode + mobile-shell enums (SmatchetUiModeIds.h). Header + the already-linked
    # SmatchetLocalization.cpp (mobileNavPageLabel localizes); otherwise
    # ImGui-free, so no extra .cpp link.
    Core/UiModeIds.test.cpp
    # Issue #979 — pure credential-trim helper applied by onPreferencesSaveAndSync
    # (trailing-space Jira email → persistent 401). Inline in the same _detail
    # header; no extra .cpp link.
    Core/PreferencesCredentialTrim.test.cpp
    # feat/dec-savediscard — pure working-copy helpers (CopyAssistantAiFields /
    # AssistantAiFieldsDiffer) behind the Assistant tab's explicit Save/Discard +
    # dirty-tab flow. Inline in the same _detail header (guarded by
    # SMATCHET_WITH_AI, which this target defines); no extra .cpp link.
    Core/PreferencesAssistantWorkingCopy.test.cpp
    # Preferences IA re-segmentation slice 1
    # (docs/plans/preferences-ia-resegmentation-and-search.md) — the
    # settings-descriptor table (pure data) + the live search filter. The filter
    # pulls the already-linked SmatchetLocalization.cpp (TranslateSource) and
    # FuzzyMatch.cpp (tier-2 fallback); only the two new source TUs need links.
    # Feature-guarded descriptor blocks follow this rig's defines, so counts are
    # asserted as lower bounds that hold in every guard configuration.
    Core/PreferencesSchema.test.cpp
    Core/PreferencesFilter.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/PreferencesSchema.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/PreferencesFilter.cpp"
    # Function-size decomposition (feat/funcsize-annotate-analysis) — pure
    # display-classification helpers extracted from AnnotateAnalysisUi::DrawContent
    # (the largest function in the tree) to cut its branch count. The _detail TU is
    # ImGui-free + AppController-free, so the test rig links just that one cpp.
    Core/AnnotateRowDisplayPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/AnnotateAnalysisUi_Window_detail.cpp"
    # Gap-map Tier 5 — pure export/clipboard escaping, quick-comment template expansion,
    # and P4-user -> Jira-account selection extracted from AnnotateAnalysisUi_Modals.cpp
    # (audit-#23's TU). The _detail TU pulls ConfigManager/P4Annotate/schema headers only.
    Core/AnnotateModalsPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/AnnotateAnalysisUi_Modals_detail.cpp"
    # Pure audit-window filter/pagination helpers extracted from SmatchetUI::drawAuditWindow.
    # The _detail TU depends only on nlohmann/json — no ImGui, no AppController.
    Core/AuditWindowFilter.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetAudit_detail.cpp"
    # Pure field-categorization / column-label helpers lifted out of
    # SmatchetUI::drawViewsDashboardWindow during its function-size decomposition.
    # SmatchetViewsDashboardUi_detail.h defines them all `inline` and pulls only
    # plain struct headers (Views.h + TrackerFieldSchema.h) — no ImGui, no
    # AppController — so the rig needs no extra .cpp link.
    Core/ViewsFieldCategorization.test.cpp
    Core/SmatchetThemeSyntaxColors.test.cpp
    # AI chat Claude-Desktop-parity Phase 5 — AI chat-panel palette per theme.
    # Mirrors SmatchetThemeSyntaxColors.test.cpp; same SmatchetTheme.cpp link.
    Core/SmatchetThemeAiColors.test.cpp
    # Regression guard for the inverted Norton Commander palette (blue-dominant, NC 2.01 menu).
    Core/SmatchetThemeNortonPalette.test.cpp
    # Mobile P1.6 — SmatchetDark accent WCAG-AA darken (0.35,0.55,0.95)->(0.26,0.42,0.72).
    # Pins both constraints: white-on-fill >= 4.5 AND accent-on-WindowBg >= 3.0. Same
    # SmatchetTheme.cpp link as the sibling theme tests; computes contrast in-test.
    Core/SmatchetThemeAccentContrast.test.cpp
    # Mobile host-injection seam #13 (PR #1043) — pure ShouldApplyDensityScale predicate
    # (SmatchetThemeDensity.h, header-only inline) behind ReapplyHostDensityScale. No extra
    # .cpp link: header-only, and SmatchetTheme.cpp + include/Ui are already in the rig.
    Core/SmatchetThemeDensity.test.cpp
    # Mobile #1122 dynamic-texture orphan guard — pure SmatchetDrawCmdTextureNeedsRebind
    # predicate (SmatchetImGuiTextureGuard.h, header-only inline, ImGui-free). No extra .cpp
    # link: the predicate is value-only; android_main.cpp pins the status constants to the
    # real ImTextureStatus_* with static_assert.
    Core/SmatchetImGuiTextureGuard.test.cpp
    # Reset-layout docking regression (PR #1198) — pure default dock-slot table +
    # key-iteration accessors (SmatchetDockNodeIds.cpp) that drive both initial docking
    # and the live-reset force-redock. ImGui-free at runtime (constexpr IDs + strcmp); the
    # rig already links ImGuiLib + include/Ui so imgui.h resolves.
    Core/SmatchetDockNodeIds.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetDockNodeIds.cpp"
    # Bottom-panel drag-to-hide / drag-to-reveal gesture thresholds (P4V-style pane
    # collapse) — SmatchetBottomPanelDragPure.h is header-only + ImGui-free; the impure
    # driver (SmatchetBottomPanelDrag.cpp) feeds live dock geometry into these decisions.
    Core/SmatchetBottomPanelDragPure.test.cpp
    # Status bar auto-hide state machine (StatusBarAutoHidePure.h) — ImGui-free header-only.
    # Covers visibility flash, hover dwell, pointer reveal, and signal tracking.
    Core/StatusBarAutoHidePure.test.cpp
    # Status bar grid row count (StatusBarRowCountPure.h) — ImGui-free header-only.
    Core/StatusBarRowCountPure.test.cpp
    # Local cache location planner (Persistence/LocalCacheDbPathPure.h) — header-only, lexical, no I/O.
    Core/LocalCacheDbPathPure.test.cpp
    # Cache status vocabulary + recovery record + startup notice wording (Persistence/LocalCacheStatusPure.h).
    Core/LocalCacheStatusPure.test.cpp
    # Desktop touchscreen gestures + touch-sized hit targets (TouchGesturePure.h,
    # Ui/TouchSizingPure.h) — header-only, ImGui-free.
    Core/TouchGesturePure.test.cpp
    Core/TouchSizingPure.test.cpp
    # Drag-to-paint checkbox gesture behind the checkbox LISTS (Views > Fields today; the
    # multi-select / Labels cell editors are blocked on a debt item): press a row and drag
    # across its neighbours to set
    # the whole run to one value. SmatchetDragCheckboxPure.h is header-only + ImGui-free; the
    # impure wrapper (SmatchetDragCheckbox.h) feeds live hit-testing into these decisions.
    Core/SmatchetDragCheckboxPure.test.cpp
    # jql-omnibox-search Stream A — pure icon/text fallback-selection predicate
    # behind SmatchetIconButton (the icon-only Refresh + icon-leading Save&Sync
    # helpers). SmatchetIconButtonLabel.h is header-only + ImGui-free; the ImGui
    # wrapper SmatchetIconButtons.cpp depends on SmatchetAreFaIconsLoaded()
    # (SmatchetImGuiFonts.cpp, not linked here) so it is deliberately NOT in the
    # rig — only the pure predicate is. No extra .cpp link.
    Core/SmatchetIconButtons.test.cpp
    Core/MarkdownPreviewLangTag.test.cpp
    Core/MarkdownConvertAdf.test.cpp
    # input-ux-w3-description-templates S1 — mention token helpers (header-only, no ImGui / md4c / json).
    Core/MarkdownMentionPure.test.cpp
    Core/MarkdownConvert.test.cpp
    Core/IssueDraft.test.cpp
    Core/IssueCreatePipeline.test.cpp
    Core/CallstackParser.test.cpp
    # Callstack format scans vs the regexes they replaced (#2311) + long-line inputs.
    Core/CallstackParserScan.test.cpp
    # Function-size decomposition (feat/funcsize-cpp-syntax-highlight) — pure
    # ImGui-free lexers extracted from CppSyntaxHighlight.cpp's draw helpers to
    # bring DrawColoredCppLine / DrawColoredCallstackLine under the 30-branch
    # cap. CppSyntaxLex.cpp has no ImGui dependency (header is pure), so the
    # test rig links just that one TU.
    Core/CppSyntaxLex.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/CppSyntaxLex.cpp"
    # Deep-review 2026-07-07 batch 2 (DR3-DR31) regression tests. Production TUs they
    # exercise (ConfigManager, TicketSyncService, LocalCacheManager, ScenarioRunner, the
    # Plane/GitHub/Linear query pure TUs) are already linked elsewhere in this target;
    # the rest assert against header-inline pure helpers, so no new source links are needed.
    Core/ConfigCredentialLoad.test.cpp
    Core/SyncEmptyFullSyncGuard.test.cpp
    Core/OfflineReplayResolveClearsCapturedBase.test.cpp
    Core/AppControllerFieldCatalogLock.test.cpp
    Core/ScenarioRunnerReplaceActive.test.cpp
    Core/ShutdownFutureDrain.test.cpp
    Core/UpdateInstallerFilenameSanitize.test.cpp
    # Auto-update installer Authenticode launch policy (header-inline pure seam; the Win32
    # WinVerifyTrust caller lives in AttachmentAppUpdateService.cpp, linked below).
    Core/UpdateInstallerSignaturePolicy.test.cpp
    # Header-only SHA-256 (Sha256.h) pinned to NIST vectors — content digest behind the Lua
    # script consent gate. No production TU to link.
    Core/Sha256.test.cpp
    # Lua script consent gate — pure decision core (LuaScriptConsent.h): fingerprint +
    # approve/block + kill-switch. Header-only; the I/O around it is LuaScriptLibraryService (next).
    Core/LuaScriptConsent.test.cpp
    # LuaScriptLibraryService: the consent gate's AppController-side I/O, now behind ILuaScriptLibraryDeps.
    Core/LuaScriptLibraryService.test.cpp
    # --- Test-coverage backlog installment: previously-untested pure Core TUs -----------------
    # NavigationHistory — back/forward JQL stack (dedup, forward-truncate, 200-entry cap).
    Core/NavigationHistory.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/NavigationHistory.cpp"
    # EngineHostContext — Unreal host-context snapshot seam (128 KiB cap, monotonic revision).
    # Pulls Logger (already linked into this target).
    Core/EngineHostContext.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Diagnostics/EngineHostContext.cpp"
    # SmatchetViewVisibility — ViewSlot -> cfg.Show* flag mapping. Uses TrackerConfig only
    # (ConfigManager.cpp already linked).
    Core/SmatchetViewVisibility.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetViewVisibility.cpp"
    # LuaAutomationHost — plugin log-sink fan-out hub (std::function only).
    Core/LuaAutomationHost.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/LuaAutomationHost.cpp"
    # SmatchetInputModifierBridge — plugin ctrl/shift modifier flags (atomics).
    Core/SmatchetInputModifierBridge.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/SmatchetInputModifierBridge.cpp"
    Core/MainThreadDispatchShutdown.test.cpp
    Core/TrackerPostTimeoutClassify.test.cpp
    Core/Tracker2xxErrorGuard.test.cpp
    Core/JqlQuoteAware.test.cpp
    Core/PlanePagination.test.cpp
    Core/CommandPaletteFilterReset.test.cpp
    Core/PaletteRowsPure.test.cpp
    Core/IconNegativeCacheBackoff.test.cpp
    Core/ResultExceptionSafety.test.cpp
    Core/McpSpawnTokenRetention.test.cpp
    # Which `cmd` calls carry the saved MCP token (CliMcpTokenPolicy.h, header-only).
    Core/CliMcpTokenPolicy.test.cpp
    Core/ViewsSaveMergeAndDelete.test.cpp
    Core/FieldEditorInlineTruncateGuard.test.cpp
    Core/LocalCacheManager.test.cpp
    # multi-grid-tabs.md Slice 5 TSan pass — concurrent seed-read (GetAllTickets) +
    # write (SaveTicket) from two std::threads; also in SmatchetTsanTests for TSan.
    Core/LocalCacheConcurrentSeed.test.cpp
    # One shared connection, serialized: rollback isolation, no nested BEGIN, re-entry throws.
    Core/LocalCacheManagerConnectionSerialization.test.cpp
    # Interruptible open: OpenOptions::Abort ends a wait on a locked file promptly.
    Core/LocalCacheManagerOpenOptions.test.cpp
    # Release gate R4: the cache format version (PRAGMA user_version) and the schema snapshot.
    Core/LocalCacheFormatVersion.test.cpp
    Core/ReleaseFixturesCompat.test.cpp
    Core/CacheSchemaSnapshot.test.cpp
    Core/LocalCacheManagerSalvage.test.cpp
    # One-time import of a legacy cache into its planned location (read-only source, init-lock, no-replace publish).
    Core/LocalCacheLocationMigration.test.cpp
    Core/LocalCacheRollback.test.cpp
    Core/LocalCacheQueueSurvival.test.cpp
    # Multi-grid Slice 1b (ADR-0018) — tickets_v2 backend-key namespacing: one-time copy
    # migration round-trip on a pre-migration fixture DB, idempotence via cache_meta flag,
    # and two-backend disjointness on a colliding numeric id. Links the production LCM TU
    # already pulled in below.
    Core/LocalCacheTicketsV2Migration.test.cpp
    Core/LocalCacheIdentityRekey.test.cpp
    Core/LocalCacheManagerLookup.test.cpp
    Core/LocalCacheManagerLookupPersist.test.cpp
    # The history of issues that left a view: reason + listing pure logic, and the service over in-memory SQLite.
    Core/LeftViewReasonPure.test.cpp
    Core/LeftViewHistoryService.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/LeftViewHistoryService.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/LeftViewReasonPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/ViewListingDiffPure.cpp"
    Core/LocalCacheManagerPendingActionsPersist.test.cpp
    # Slice G Phase 1 (testing-surface.md §6 Gap 6, plan slice-g-db-corruption.md) —
    # characterizes today's corrupt/truncated cache-file-on-open behaviour: the ctor's
    # schema-init runs OUTSIDE the WAL-pragma try/catch, so a non-SQLite/truncated file throws
    # past the ctor (Pillar-3 startup-crash gap), while a zero-byte file opens fresh. Pins the
    # throw so the planned Phase-2 graceful-rebuild lands as a deliberate test diff. File-backed
    # (the throw is on the on-disk header read), so it uses the shared support/TempDbFile.h RAII
    # helper. Links the production LCM TU already pulled in below.
    Core/LocalCacheManagerCorruption.test.cpp
    # Slice-G Phase 3 / G2 — concurrent-open contention: a stampede of threads constructing a
    # LocalCacheManager on ONE on-disk path must all survive (busy_timeout + the G2 schema-init
    # backoff-retry absorb a transient SQLITE_BUSY instead of crashing the ctor). [high-risk]
    # (timing-dependent), file-backed via support/TempDbFile.h. Links the production LCM TU below.
    Core/LocalCacheManagerContention.test.cpp
    # Pure classification behind LCM corrupt-cache recovery — header-only seam
    # (Source/Core/include/Persistence/SqliteOpenRecoveryPure.h); pins the transient
    # SQLITE_BUSY/CANTOPEN/IOERR codes the file-backed corruption test cannot force. No .cpp to link.
    Core/SqliteOpenRecoveryPure.test.cpp
    # Pure collaboration preflight + TrackerError→VoidResult mapping shared by the AppController
    # collaboration delegators (Source/Core/include/Tracker/CollaborationPreconditionPure.h). Pins
    # the guard ordering + user-facing strings the pending #21 bool→VoidResult flip must preserve;
    # AppController.cpp is not in the rig, so this header-only seam is the only place to verify it.
    # No .cpp to link.
    Core/CollaborationPreconditionPure.test.cpp
    # Multi-grid Slice 1c (ADR-0018) — pending-queue backend_key: ADD-COLUMN migration
    # idempotence on a pre-1c fixture DB, one-time stamp migration, backend-scoped replay
    # matching (A-rows replay, B-rows stay queued), dead-letter key carry + restore. Links
    # the production LCM + OfflineQueueService TUs already pulled in below.
    Core/OfflineQueueBackendKey.test.cpp
    # Multi-grid Slice 3 pre-staged debt (debt.md 2026-06-07) — replay workers latch STRONG
    # role handles: swap-during-replay completes against the latched backend (create tick)
    # and swap-to-null / context-retirement shape does not crash (field-edit tick).
    Core/OfflineQueueBackendSwap.test.cpp
    # Multi-grid Slice 4 (plan item 20) — TWO live backends (Jira + GitHub panes) over ONE
    # shared queue DB, queuing interleaved while offline then replaying: each backend replays
    # ONLY its own backend_key rows (strict-equality filter under logical concurrency), dead
    # rows under both keys coexist + restore under their own key, and a swap-mid-replay never
    # leaks across keys. Real-thread/TSan concurrency is gated to Slice 5. Links the production
    # LCM + OfflineQueueService TUs already pulled in below.
    Core/OfflineQueueTwoBackendReplay.test.cpp
    # Issue #1081 — backend switch racing in-flight sync workers: publish-under-lock contract
    # (SwapBackendIfTrackerChanged), capture-then-check backend-generation token (offline
    # replay RefreshLocalData drop + create-replay key latch), and the pure
    # PaneSyncKickPolicy.h decision helpers (sync-storm damping + stale-kick drop). Links the
    # TicketSyncService + OfflineQueueService TUs already pulled in below.
    Core/BackendSwitchRace1081.test.cpp
    # The grid's "every cell read-only because of the field catalog" test and the cue it shows above
    # the table (TicketGridModel.h). Header-only pure decisions.
    Core/PaneCatalogReadOnly.test.cpp
    # ISyncCache contract (ADR-0020): dual-impl spec for the cache seam — identical assertions
    # against the real LocalCacheManager(":memory:") AND FakeSyncCache (the fake-fidelity gate).
    # SQLite-backed by design (real half) — named-exempt from the purity guard below.
    Core/SyncCacheContract.test.cpp
    # The ONE retained service-vs-real-SQLite case (ADR-0020 grill Q3 option 3): per-service-path
    # backstop for fake divergence. SQLite-by-design — named-exempt from the purity guard below.
    Core/OfflineQueueServiceRealCacheSmoke.test.cpp
    # AI chat Claude-Desktop-parity Phase 3 — SQLite-backed chat-history CRUD
    # against the same LCM SQLite path. Production target globs LCM.cpp, so the
    # test rig only needs the test TU itself (no separate cpp link).
    Core/LocalCacheManagerChat.test.cpp
    # The chat_persist worker against real in-memory LCMs: it resolves the cache per op, so a
    # cache recreate (swap + free) is followed and a withdrawn (null) cache is retried, never
    # dereferenced. Self-gates on SMATCHET_WITH_AI like the chat TU above.
    Core/SmatchetChatPersistWorker.test.cpp
    Core/BackendAuditTrail.test.cpp
    # security #10 regression guard — the offline-queue create audit copy of the draft must be
    # structurally redacted (RedactJson over the parsed payload) while the enqueued/replayed
    # payload retains the real field values. Links IssueDraft.cpp + BackendAuditTrail.cpp (both
    # already in the src list below); no extra .cpp link needed.
    Core/OfflineQueueDraftAuditRedaction.test.cpp
    Core/IssueCreatePipelineIntegration.test.cpp
    Core/P4AnnotateParse.test.cpp
    Core/P4AnnotateParseScan.test.cpp
    # Slice 3 of autonomous-debugging-no-creds — runner-seam fake exercises
    # P4Annotate.cpp's P4RunCommand path via AnnotateAnalysisConfig::P4RunOverride,
    # without spawning the real `p4` binary. FakeP4Runner.h lives in
    # tests/support/ (already on the include path).
    Core/P4AnnotateE2E.test.cpp
    Core/P4DescribeCacheE2E.test.cpp
    # #21 Result<T> migration of the two P4 changelist queries (P4ChangesForUser +
    # P4FirstSubmittedChangelistOnCalendarDay) — same runner-seam fake, no p4 spawn.
    Core/P4ChangeQueriesResult.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/P4Annotate.cpp"
    Core/TrackerLabelsPure.test.cpp
    Core/TrackerLabelListPure.test.cpp
    # WS2 / Issue #1068 — runtime TLS-trust seam (ResolveSslConfig + process-global CA-path
    # holder). Pure + cpr-free; links Source/Core/src/Tracker/TrackerHttpPure.cpp below.
    Core/TrackerHttpSslPure.test.cpp
    Core/TrackerIssueExistsProbe.test.cpp
    Core/TrackerDateTimePure.test.cpp
    Core/TrackerFieldValueParseExplain.test.cpp
    Core/TrackerInputNormalisePure.test.cpp
    Core/JqlQueryValidatePure.test.cpp
    Core/TicketFieldEditorLongTextPure.test.cpp
    # Shared value-dropdown (docs/plans/shared-dropdown-recents.md): the ImGui-free row model
    # (header-only) and the recent-picks store (links Source/Core/src/RecentSelections.cpp below).
    Core/FilterDropdownPure.test.cpp
    Core/RecentSelections.test.cpp
    Core/TrackerOptionDropdown.test.cpp
    Core/TicketFieldEditorCommitPolicyPure.test.cpp
    # Security finding #13 — automation count-hook abort policy (shutdown + runaway budget).
    # Header-only pure predicate; no extra production .cpp to link.
    Core/LuaAutomationHookPolicyPure.test.cpp
    # SSRF guard — Lua imgui.image http(s)-URL refusal allowlist. Header-only pure predicate.
    Core/LuaImagePathPolicyPure.test.cpp
    # Which local file an icon path may name, and which paths reach the disk at all. Header-only.
    Core/FieldIconPathConfine.test.cpp
    # Which Lua function names a scenario may bind as a cell provider. Header-only.
    Core/LuaScenarioProviderNamePure.test.cpp
    # issue #2144 — Lua scripts-root derivation: answerable before Initialize latches
    # luaScriptsDirectory_ (plugin OnEarlyInit runs first), and empty rather than cwd-relative
    # when nothing is configured. Header-only pure decision; no extra production .cpp to link.
    Core/LuaScriptsRootPure.test.cpp
    Core/TicketFieldEditorDurationPopupPure.test.cpp
    # Growing text fields, the duration suggestions list, the worklog dialog's recent values. Header-only.
    Core/TextCapPure.test.cpp
    Core/DurationSuggestionsPure.test.cpp
    Core/WorklogRecentsPure.test.cpp
    # Time-tracking sort comparator lifted from TicketGridModel.cpp (TEST_COVERAGE_GAP_MAP.md
    # Tier 1 #1) — dependency-light, so tests link it without the grid model's heavy deps.
    Core/TicketGridDurationSortPure.test.cpp
    # Grid column sort comparator + date/attachment field classifiers, lifted out of
    # TicketGridModel.cpp (whose render-plan/column-builder code pulls the ImGui-coupled grid
    # draw headers). ImGui-free after the split, so tests link it without those deps.
    Core/TicketGridSortPure.test.cpp
    # Grid text-filter predicate lifted out of SmatchetActiveProjectGridTable.cpp — full-text
    # match over the ticket id + every displayable field value (raw JSON payloads are skipped;
    # user fields arrive as display names). Self-contained, no extra closure to link.
    Core/TicketGridFilterPure.test.cpp
    # The shared matcher the filter above and every picker match through (TextMatchPure.h).
    Core/TextMatchPure.test.cpp
    # Ticket-grid column display-order consistency + visual-order permutation predicates,
    # lifted out of SmatchetActiveProjectGridTable.cpp. Header-only pure predicates over
    # plain vectors; no extra production .cpp to link.
    Core/GridColumnOrderPure.test.cpp
    # Key-cell "Copy N selected rows as CSV": row -> ticket-index mapping + RFC 4180 line join
    # (GridCopyPure.h) and CsvEscapeField (StringUtil.h). Header-only; no extra production .cpp.
    Core/GridCopyPure.test.cpp
    # Rows a grid gesture acts on: the range's member rows and the bulk-edit menu's rows (Ui/GridSelectionRowsPure.h).
    # Header-only; no extra production .cpp.
    Core/GridSelectionRowsPure.test.cpp
    # Grid cell-cursor math (Ui/GridCursorPure.h), header-only; no extra production .cpp.
    Core/GridCursorPure.test.cpp
    # Grid undo history (Ui/GridUndoPure.h), header-only; no extra production .cpp.
    Core/GridUndoPure.test.cpp
    # Queue rows of edits that are still in memory (Sync/HeldFieldEditRows.h, Ui/KeptEditRows.h). Header-only.
    Core/HeldFieldEditRows.test.cpp
    Core/KeptEditRows.test.cpp
    # The run of edits one "saved" toast stands for, and why a grid cell is read-only. Header-only.
    Core/SavedToastRunPure.test.cpp
    Core/GridReadOnlyPure.test.cpp
    # Edit menu enabled state (Ui/EditMenuPure.h): which Edit items are on (audit #159). Header-only.
    Core/EditMenuPure.test.cpp
    # ViewDefinition::Columns — the ordered-column-list model replacing ColumnOrder +
    # ColumnWidths + an independently-mutable Fields (column-view-save-simplification).
    # Header-only pure helpers over ViewDefinition; no extra production .cpp to link.
    Core/ViewColumnsPure.test.cpp
    # Update-check release-tag parser lifted from AttachmentAppUpdateService.cpp (CPP_CODE_AUDIT.md
    # #17) — cpr-free pure seam so it links + fuzzes without the update service's HTTP deps.
    Core/SemanticVersionPure.test.cpp
    # Grid-cell render-model builders lifted from TrackerGridFieldDisplay.cpp (gap map Tier 1
    # #3) — the untrusted tracker-value parse/format layer, ImGui-free after the extraction.
    Core/TrackerGridFieldDisplayPure.test.cpp
    # Gap map Tier 1 #5 — the JQL / Plane query-suggest engines behind their catalog-vector
    # seams (the whole per-keystroke tokenizer/mode/suggestion pipeline; shells forward from
    # AppController). TrackerQuerySuggestCommon.cpp + JqlEscape.cpp already linked below.
    Core/JqlSuggestEnginePure.test.cpp
    Core/PlaneQuerySuggestEnginePure.test.cpp
    # Readable echo of the account ids a user-field clause carries.
    Core/JqlUserDisplayPure.test.cpp
    # Gap map Tier 1 #6 — merge-watch notify endpoint request-validation core.
    Core/MergeWatchNotifyPure.test.cpp
    Core/IsDescriptionLikeFieldId.test.cpp
    Core/SmatchetFieldViewerKindPure.test.cpp
    Core/TrackerFieldDisplayTextPure.test.cpp
    Core/TrackerFieldPayloadPure.test.cpp
    Core/TrackerFieldCatalogPure.test.cpp
    Core/TicketSyncService.test.cpp
    # EditMetaCacheService (AppController god-object decomposition Phase 1) — per-issue +
    # per-issue-type editmeta cache: optimistic-unloaded, status/priority/components carve-outs,
    # sprint/timetracking, loaded-deny, issuetype fallback, Ensure success/failure, Refresh,
    # Prune, and the #975 kick-time component-options warm. Drives a header-only FakeEditMetaDeps
    # (shared_ptr<FakeTrackerClient> + GridContextFieldCatalog) — no AppController/ImGui/cpr/
    # SQLite. Production TU added to the prod-src block below; ProjectResolver.cpp (its
    # ExtractIssueKeyPrefix dep) is already linked in this target.
    Core/EditMetaCacheService.test.cpp
    Core/EditMetaScopePure.test.cpp
    # FieldEditPipelineService (AppController god-object decomposition Phase 2) — the field-edit
    # network pipeline: regular/sprint/timetracking success, read-only + editmeta-deny blocks,
    # 400-retry editmeta refresh, offline-prepare contract, ApplyFieldEditResult. Drives a
    # header-only FakeFieldEditDeps + FakeEditMetaDeps + real EditMetaCacheService — no
    # AppController/ImGui/cpr/SQLite. Production TU added to the prod-src block below; the audit
    # pair (BackendAuditTrail + FieldEditAuditSource) it links is already in this target.
    Core/FieldEditPipelineService.test.cpp
    Core/FieldEditBulkCommit.test.cpp
    # ConnectivityMonitorService (AppController god-object decomposition Phase 3) — the tracker
    # connectivity-probe FSM: the banner-formatter matrix (error-priority / session-note / both-
    # warnings / snapshot-catalog / suffix-dedup / truncation — first-ever banner coverage), the
    # probe -> state mapping, a probe-down -> recovery sequence, two-writer banner reconciliation,
    # and the deferred-success / refetch one-shot latches. Drives a header-only FakeConnectivityDeps
    # + FakeTrackerClient — no AppController/ImGui/cpr/SQLite. Production TU added to the prod-src
    # block below; RedactHttpBodyForLog (TrackerHttpPure.cpp, cpr-free) already linked in this target.
    Core/ConnectivityMonitorService.test.cpp
    # AttachmentAppUpdateService (AppController god-object decomposition Phase 4) — the attachment-open
    # dispatch + app-version helpers. Covers the deterministic pre-download decision logic: collection-
    # handler dispatch, the no-handler URL fallback, the preview-handler early-rejection branches, and
    # the compile-time version-helper contract. Drives a header-only FakeAttachmentAppUpdateDeps (a
    # plain HostCallbacks struct + recorded OpenUrl/RequestAppQuit) — no AppController/ImGui/SQLite. The
    # production TU pulls <cpr/cpr.h> for the network paths, so it is registered ONLY in this
    # cpr-linked SmatchetTests rig (not the cpr-free TSan / pure-sync rigs); the service has no mutex,
    # so there is no TSan race to cover. Production TU added to the prod-src block below.
    Core/AttachmentAppUpdateService.test.cpp
    # The updater's update check and download guards (release gate R8); also in SmatchetCommandsTests.
    Core/AppUpdateCheck.test.cpp
    Core/AppUpdateListing.test.cpp
    # Issue #979 — ITrackerBackendFactory::Create(trackerType, cfg) must receive the
    # caller's LIVE cfg (never a disk re-read racing the debounced prefs save).
    # Exercises the TicketSyncService swap path with a recording factory; no extra
    # production .cpp beyond what TicketSyncService.test.cpp already links.
    Core/TrackerBackendFactoryConfig.test.cpp
    Core/OfflineQueueServiceRuntime.test.cpp
    Core/OfflineQueueRowActions.test.cpp
    Core/PendingActionQueueService.test.cpp
    Core/QueuedRowDiscards.test.cpp
    Core/ReplayReachability.test.cpp
    Core/ReplaySchedule.test.cpp
    Core/PendingActionPolicyPure.test.cpp
    Core/PendingActionSubmitAsync.test.cpp
    Core/AnnotateContextCommentPure.test.cpp
    Core/OfflineFieldEditMerge.test.cpp
    # ADR-0016 — pure scalar offline-conflict classifier (ServerMovedFromBase). Header-only
    # policy (OfflineFieldConflictPolicy.h), zero banned includes; no extra .cpp link.
    Core/OfflineFieldConflictPolicy.test.cpp
    Core/ConfigManager.test.cpp
    Core/DescriptionTemplatePure.test.cpp
    Core/ComposerMentionPure.test.cpp
    Core/MarkdownFormatPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/MarkdownFormatPure.cpp"
    Core/JiraBackendInstancesPure.test.cpp
    Core/CacheBackendKeyPure.test.cpp
    # TestEnvGuard extras persist. Same contract as ConfigManager.test.cpp and
    # ConfigSecretPersist.test.cpp in this target. Not a bucket-E UI case.
    Core/JiraBackendInstancesPersist.test.cpp
    # A stored tracker token is used only for the site it was saved for.
    Core/ConfigSecretSite.test.cpp
    # audit H2 — pure POSIX secret-at-rest loose-permission decision (IsLooseConfigFileMode,
    # defined in ConfigManager_PathUtils.cpp which is already linked below). No extra .cpp.
    Core/ConfigSecretFilePerms.test.cpp
    Core/ConfigSecretPersist.test.cpp
    # audit H2 follow-up — AtomicWriteTextFile POSIX hardening (O_NOFOLLOW + fchmod 0600), the
    # filesystem-bound write path (public static in ConfigManager_PathUtils.cpp, already linked
    # below). POSIX assertions run on the Linux ctest jobs; the round-trip runs everywhere. No extra .cpp.
    Core/ConfigAtomicWriteSecurity.test.cpp
    # BACKLOG_CODE_REVIEW.md C5 — the layer-0 FileIo module. Drives smatchet::fileio::ScopedFileLock
    # (Source/Core/src/FileIo.cpp, linked below) and the BackendAuditTrail append path that is its
    # first non-Config consumer. Both production TUs are already in this target's src list.
    Core/FileIoScopedFileLock.test.cpp
    # FI-3 — WriteFileAtomically / FileContentEquals / IsTempSiblingOf (FileIo.cpp linked below); also in
    # the Linux subset.
    Core/FileIoAtomicWrite.test.cpp
    # The startup sweep of orphaned config temp siblings (Config/ConfigTempSweep.cpp linked below).
    Core/ConfigTempSweep.test.cpp
    # security backlog 2026-05-17 — pure CR/LF/NUL strip for header-bound config fields
    # (SanitizeConfigStringValue, defined in ConfigManager_PathUtils.cpp linked below). No extra .cpp.
    Core/ConfigStringSanitize.test.cpp
    # vsync-toggle plan — header-only live vsync hub (VsyncControl.h): Set/Get +
    # boot precedence (env > CLI flag > config). Pure C++14, no GLFW, no extra .cpp.
    Core/VsyncControl.test.cpp
    Core/ConfigMigration.test.cpp
    Core/ToolbarConfig.test.cpp
    # Pure helpers extracted from SmatchetToolbarUi::RenderEditor during the
    # function-size decomposition (header-only inline in
    # Source/Core/src/Ui/SmatchetToolbarUi_detail.h). Links the IconCatalog TU
    # below for SmatchetToolbarIconGlyph; no extra source needed.
    Core/ToolbarEditorPure.test.cpp
    Core/IconCatalog.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetIconCatalog.cpp"
    Core/SingleClickEditConfig.test.cpp
    Core/AiSseParser.test.cpp
    # autonomous-debugging-no-creds § Slice 4 — verifies the StubAiClient
    # test-infrastructure header (tests/support/StubAiClient.h) honours its
    # AiCancelToken contract. Pure C++14 — no HTTP, no cpr, no production
    # AI client. Header-only stub; no extra .cpp source.
    Core/StubAiClientCancel.test.cpp
    Core/AgentsMdLoader.test.cpp
    Core/AiClientFactory.test.cpp
    Core/AiNdjsonParser.test.cpp
    Core/AiContextBuilder.test.cpp
    Core/AiErrorRedact.test.cpp
    # Header-only shared AI-client wire plumbing (Source/Core/include/AiWirePure.h).
    Core/AiWirePure.test.cpp
    # PR-12 — per-client cancel + error-body redaction regressions driving the
    # REAL OpenAiClient / AnthropicClient / OllamaClient (CORE sources below) over
    # a real cpr HTTP round-trip at an in-process httplib loopback server
    # (tests/support/AiHttpFixture.h). cpr + httplib bound — these belong in this
    # cpr-bearing rig, NOT the cpr-free TSan / SQLite-free rigs (the AI clients
    # pull <cpr/cpr.h>; the fixture pulls <httplib.h>, both already linked below).
    Core/AiClientCancel.test.cpp
    Core/AiClientErrorRedact.test.cpp
    Core/AiClientReplyEnd.test.cpp
    # PR #991 — pure Ollama stream-error message formatting (transport + non-2xx
    # HTTP) extracted from OllamaClient::SendStreaming. OllamaStreamError.cpp is
    # cpr-free (delegates body redaction to AiErrorRedact), linked in the CORE
    # source block below; this entry adds the doctest TU.
    Core/OllamaStreamError.test.cpp
    # DR26 — Ollama /api/chat request-body shape: the system prompt must be a
    # leading {role:"system"} message, not the ignored top-level `system` field.
    Core/OllamaRequestBody.test.cpp
    Core/AiModelCatalog.test.cpp
    # Pure helpers extracted from AiAssistantController::RunRequest (monoliths
    # decomposition). Header-only — the helpers are `inline` in
    # AiAssistantController.h; no extra .cpp source.
    Core/AiAssistantSystemPrompt.test.cpp
    # Pure agents.md cache-validity decision (AgentsMdCacheStillValid) extracted
    # from AiAssistantController::BuildChatPayload. Regression cover for the #1xxx
    # CodeRabbit finding (auto-discover toggle must invalidate the cache).
    # Header-only — the helper is `inline` in AiAssistantController.h; no .cpp.
    Core/AiAgentsMdCacheValidity.test.cpp
    Core/AiPrefsValidator.test.cpp
    Core/AiEndpointSanitize.test.cpp
    # Gap map Tier 1 #8 — Test-connection pre-network half (credential-slot routing,
    # default-URL fallback, key strip, sanitiser gate).
    Core/AiPrefsTestConnectionPure.test.cpp
    # First-send outbound-context consent gate (security audit 2026-05-17 P2).
    # Header-only pure logic in Source/Core/include/AiOutboundConsent.h — the
    # consent predicate + modal-row builder; no extra .cpp linked (the ImGui
    # modal that consumes the rows stays out of the cpr-free rig).
    Core/AiOutboundConsent.test.cpp
    # Pure rate-limit decision for the ai.prompt Lua glue (security audit H5 /
    # E6). Header-only (Source/Core/include/AiLuaPromptRateLimit.h); no extra
    # .cpp source — the glue calls the helper, the helper is the testable unit.
    Core/AiLuaPromptRateLimit.test.cpp
    Core/CliArgCoercion.test.cpp
    Core/CliExitCodes.test.cpp
    # Header-only (Source/Standalone/CliMcpCallFailure.h), against a loopback httplib server.
    Core/CliMcpCallFailure.test.cpp
    # Header-only (Source/Standalone/FrameLoopException.h); CrashSink.cpp is linked below.
    Core/FrameLoopException.test.cpp
    Core/CliSpawnExit.test.cpp
    # EmitEnvelope flushes stdout before returning (the Bucket-E lane read an unflushed, lost envelope as a collapse).
    Core/CliEnvelopeEmit.test.cpp
    # Source-aware destructive guard (security audit 2026-06-13 #2/#3). Pure
    # trust predicate RequiresExplicitConfirm + IsAutomationSource live inline in
    # Source/Core/include/Commands/Command.h — no extra .cpp linked (the registry
    # TU + handlers stay out of the cpr-free rig).
    Core/CommandSourceTrust.test.cpp
    # command-input-hardening Phase 0 — pure opt-in numeric-range + max-length arg
    # bounds (Source/Core/include/Commands/ParamBoundsPure.h); header-only, no .cpp link.
    Core/ParamBoundsPure.test.cpp
    # Sums and strides built from scenario arguments (Commands/Scenarios/ScenarioFrameMathPure.h); header-only.
    Core/ScenarioFrameMathPure.test.cpp
    # nightly-monkey-tester Layer 1a — the monkey's shared arg synthesizer
    # (Source/Core/include/Commands/ParamValueSynthPure.h) + seeded fuzz generators
    # (tests/monkey/CommandArgSynth.h): pins seed-replay determinism and that every probe
    # genuinely fails the real ParamValueWithinBounds/required rule (pre-handler reject).
    # Header-only, no .cpp link; needs tests/monkey on the include path (added below).
    Core/CommandArgSynth.test.cpp
    # json-fwd-swap-by-value-carriers: pins the std::shared_ptr<nlohmann::json>
    # boxing of Command.h's Default/Details/Data members + the readers' null-ptr
    # guards (Success/ToWireJson/ToJson/BuildJsonSchema). Links Command.cpp, which
    # is already pulled into this rig below for the scenario-registry tests.
    Core/CommandResultBoxing.test.cpp
    # Path-confinement leaf (Source/Core/include/Commands/PathConfinement.h) —
    # header-only; pins ConfinePathUnderBase / ConfinePathUnderSubdir traversal
    # rejections + the symlinked-subdir escape regression from the security-audit
    # MCP file-command confinement. No extra .cpp source.
    Core/PathConfinement.test.cpp
    # Confine-safe --spawn outLog basename derivation (MakeConfineSafeSpawnOutLogBasename) —
    # the trust boundary the spawn parent crosses before forwarding outLog to a confined child:
    # strips every directory component + `..` to a leaf, falls back to outlog.txt, and adds a
    # random "spawn-<entropy>-" prefix so concurrent spawns never collide. Has a real .cpp source
    # (random draw), so the production TU is linked here, not header-only.
    Core/SpawnOutLogBasename.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Scenarios/SpawnOutLogBasename.cpp"
    # header-only; pins the screenshot-scenario confinement wrapper's fail-closed
    # escape rejections (absolute / ".." / empty) + scenario-prefixed reject message
    # (#1566 arbitrary-file-write class on the MCP/Lua-reachable screenshot scenarios).
    Core/ScenarioScreenshotPath.test.cpp
    Core/DictationInsertionRouter.test.cpp
    Core/AiAssistantInputSeedDecision.test.cpp
    Core/AiAssistantSendButton.test.cpp
    Core/AiComposerPure.test.cpp
    # Pure layout-arithmetic + picker-resolution helpers extracted from
    # SmatchetAiAssistantUi.cpp during the function-size decomposition. Header-only
    # (Source/Core/include/Ui/SmatchetAiAssistantUi_detail.h); no extra .cpp source.
    Core/AiAssistantUiDetail.test.cpp
    # AI chat Claude-Desktop-parity Phase 1 — pure relative/absolute time
    # formatter for the hover action row. No ImGui dep; production TU is
    # auto-globbed into CORE_SOURCES by the root CMakeLists, this entry
    # links it into the doctest rig.
    Core/AiChatTimestamp.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AiChatTimestamp.cpp"
    # Slice 5 of autonomous-debugging-no-creds — snapshot test pinning the set
    # of scenario names registered by RegisterAllScenarios(). The test calls
    # ListNames() only — never invokes the factory lambdas — so it does not
    # need any scenario implementation TUs linked, only ScenarioRunner.cpp
    # (for ListNames/RegisterFactory), Command.cpp (for CommandResult), and
    # the registry TU itself.
    Core/SmatchetScenarioRegistry.test.cpp
    Core/SmatchetScenarioRegistry.stubs.cpp
    Core/ScenarioCaptureSizing.test.cpp
    # ProbeScenario / ProbeScope — lambda-driven programmatic scenario + the
    # stack-scoped register/unregister RAII. Exercises only the AppController-free
    # surface (Name / IsDone / factory lifecycle); links ProbeScenario.cpp +
    # ScenarioRunner.cpp (already below).
    Core/ProbeScenario.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Scenarios/ProbeScenario.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Scenarios/SmatchetScenarioRegistry.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Scenarios/ScenarioCaptureSizing.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Scenarios/ScenarioRunner.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Command.cpp"
    # Gap-map Tier 3 — handler-body coverage for the facet-based Builtin command TUs
    # inside this rig (the scenario sweep + the Linux-only SmatchetCommandsTests cover
    # registration/pre-handler against a real AppController; this puts the handler
    # bodies in the OpenCppCoverage denominator). Fake IApp* facets live in the test.
    # CommandRegistry.cpp + FuzzyMatch.cpp join so Dispatch (confirm gate, validation,
    # alias + fuzzy resolution) runs for real; their deps (ConfigManager, Logger,
    # BoundedJsonParse) are already linked. Meta/Config take no app object (registry-
    # introspection + ConfigManager singleton), so they join here too. Fields rides the
    # narrow IAppFields facet (list/get/refresh/icon_for) driven by a fake in the test.
    # The remaining AppController-coupled Builtin TUs (Perf/Ai) and the UI-session ones
    # (Debug/Ui/BugReport/Scenario/UiTest) stay out — SmatchetCommandsTests lane's job.
    Commands/BuiltinFacetCommands.test.cpp
    Core/CommandRegistryConcurrency.test.cpp
    Core/CommandRegistryArgCoercion.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/CommandRegistry.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/FuzzyMatch.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Builtin/BuiltinCommands_Helpers.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Builtin/BuiltinCommands_App.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Builtin/BuiltinCommands_Meta.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Builtin/BuiltinCommands_Config.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Builtin/BuiltinCommands_Tickets.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Builtin/BuiltinCommands_Sync.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Builtin/BuiltinCommands_Users.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Builtin/BuiltinCommands_Offline.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Builtin/BuiltinCommands_Attach.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Builtin/BuiltinCommands_Automation.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Builtin/BuiltinCommands_Fields.cpp"
    # PR2 of docs/design/github-tracker-backend.md — pure helpers + label diff.
    Core/LabelEditDiffPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LabelEditDiffPure.cpp"
    Core/GitHubClientHelpers.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubClientHelpers.cpp"
    # github-tracker-backend.md PR7 — pure write-path plan builder (fields→PATCH body,
    # milestone title lookup, label-name extraction). TrackerFieldPayloadPure.cpp
    # (SplitCommaSeparatedTrimmed) + StringUtil are already linked in this rig.
    Core/GitHubMutationPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubMutationPure.cpp"
    # github-projects-v2-fields.md — pure GraphQL documents + catalog/items/item-id
    # parsers + grid-string→ProjectV2FieldValue builder + name slugifier. cpr-free.
    Core/GitHubProjectsV2Pure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubProjectsV2Pure.cpp"
    # linear-tracker-backend.md Slice 1 — pure GraphQL/parse helpers.
    Core/LinearClientHelpers.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearClientHelpers.cpp"
    Core/LinearIssueMappingPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearIssueMappingPure.cpp"
    # The issue history behind "why did it leave the view" (S13a).
    Core/LinearHistoryPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearHistoryPure.cpp"
    Core/LinearQueryFromJql.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearQueryFromJql.cpp"
    # linear-tracker-backend.md Slice 3 — pure write-path builders/parsers.
    # Main rig only (not the TSan subset): BuildIssueCreateInput takes an
    # IssueDraft, whose header pulls CachedTicket → SQLite, so the TU is not
    # SQLite-free. No threading surface, so the TSan rig loses nothing.
    Core/LinearMutationPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearMutationPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearMentionPure.cpp"
    # pure grid-search input classifier
    # (Jql | TicketKey | TitleSearch). Header-only (Source/Core/include/Ui/
    # GridSearchInputClassifier.h); reuses ExtractIssueKeyPrefix (ProjectResolver.cpp)
    # + ParseGitHubIssueKey (GitHubClientHelpers.cpp) — both already linked above,
    # so no new production TU.
    Core/GridSearchInputClassifier.test.cpp
    # The facet chips' decisions (header-only Ui/GridFacetChipsPure.h; QueryFacetClausesPure.cpp is listed below).
    Core/GridFacetChipsPure.test.cpp
    # The line under the grid search box (header-only Ui/GridSearchBoxPure.h): line priority, the re-validation
    # key and the tracker-refusal watch. IsBlockingQueryError comes from JqlQueryValidatePure.cpp, linked above.
    Core/GridSearchBoxPure.test.cpp
    # Which system fonts hold the Chinese, Japanese and Korean glyphs, in which order (header-only).
    Core/CjkFontFilesPure.test.cpp
    # docs/plans/shipped/log-a-bug-github.md Slice 2 — pure half of the bug-report
    # service (target/PAT resolution + title + relay request) + redaction + censor. The
    # heavy half (BugReportService.cpp: cpr/host/AppController) is NOT linked here.
    Core/BugReportBody.test.cpp
    # RedactLogLine scans vs the regex pipeline they replaced (#2304) + long-token inputs.
    Core/TextRedactionScan.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Diagnostics/BugReportBody.cpp"
    # What a problem report holds, how it is redacted, and that none of it is read as markup (work item 05, PR 1).
    Core/ReportDocument.test.cpp
    Core/ReportRedactor.test.cpp
    Core/ReportTextSafety.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Diagnostics/ReportDocument.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Diagnostics/ReportRedactor.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Diagnostics/ReportTextSafety.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Privacy/TextRedaction.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Imaging/ScreenshotCensor.cpp"
    # debug.log_tail selection rules (header-only; Logger.cpp + TextRedaction.cpp are
    # already linked into this rig). The command body is only dispatchable from the
    # Linux-only SmatchetCommandsTests target, so the selection semantics — newest-N,
    # filter-before-tail, and the redacted-at-ingest property the command relies on —
    # are covered here so the required Windows lane carries them too.
    Core/LogTailSelect.test.cpp
    # docs/plans/whisper-prefs-plugin-surface.md S1 — IPlugin capability query + page ordering.
    # Header-only (PluginHost.cpp needs AppController and is not linked into this rig).
    Core/PluginCapabilities.test.cpp
    # docs/plans/shipped/about-dialog-help-menu.md Slice 3 — Help > About pure data
    # layer. AboutInfo.cpp takes no AppController (version/repo arrive as strings),
    # so the rig links it without cpr/SQLite; it does pull HostMachineInfo.cpp (the
    # OS/arch/emulation probes shared with BugReportService) and ConfigManager,
    # already linked below. The generated SmatchetBuildInfo.h reaches it through
    # SmatchetCoreInterface's include dir — a broken CMake codegen fails the
    # "generated dep manifest is present" case here.
    Core/AboutInfo.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Diagnostics/AboutInfo.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Diagnostics/HostMachineInfo.cpp"
    # Help > About app icon — the .ico unpacker behind the baked-in app icon. Pure byte parsing
    # with no ImGui/texture dependency (the upload half lives in SmatchetImageTextureCache and is
    # not linked here), so the truncation/malformed-header cases run headless.
    Core/IcoDecode.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/SmatchetIcoDecode.cpp"
    # FI-1 — SmatchetImageTextureCache destroy lifecycle against a headless ImGui context (eviction
    # queue, per-frame tick with a simulated backend, DropAllForContextTeardown). This is the one rig TU
    # that holds the single STB_IMAGE_IMPLEMENTATION; ASan/LSan lanes catch a texture the cache leaks.
    Core/SmatchetImageTextureCacheTeardown.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/SmatchetImageTextureCache.cpp"
    # log-a-bug-github Phase 2 — crash marker survival + next-launch consume.
    Core/CrashSink.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Diagnostics/CrashSink.cpp"
    # quick-create-issue-unreal-context — pure host-engine-snapshot → markdown
    # formatter behind the quick-create description prefill (toggle filtering,
    # actor cap, log-tail truncation). ConfigManager.cpp (TogglesFromConfig's
    # TrackerConfig) is already linked below; no other production TU needed.
    Core/EngineContextFormat.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Diagnostics/EngineContextFormat.cpp"
    # SECURITY_AUDIT_2026-06-13 LOW — Logger file sink now redacts on the persist
    # path (Logger.cpp + TextRedaction.cpp already linked into this rig below).
    Core/LoggerFileSinkRedaction.test.cpp
    # The file sink stops every time it is told to (#3154).
    Core/LoggerFileSinkStop.test.cpp
    # PR5 of docs/design/github-tracker-backend.md — JQL → GitHub-search translator.
    Core/GitHubQueryFromJql.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubQueryFromJql.cpp"
    # The clause editor behind the grid's facet chips (input UX Wave 3); both translators and
    # TrackerQuerySuggestCommon.cpp are linked in this rig.
    Core/KeyListQueriesPure.test.cpp
    Core/QueryFacetClausesPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/QueryFacetClausesPure.cpp"
    # Views that name their issues: the exact query form, the place it belongs to, and its sync. The key parsers
    # (GitHubClientHelpers.cpp) and the host grammar (HttpsAuthorityPure.cpp) are linked here already.
    Core/NamedIssueView.test.cpp
    Core/TrackerWebAddressPure.test.cpp
    Core/NamedIssueSync.test.cpp
    Core/PaneRowRule.test.cpp
    Core/TrackerLinkGesturePure.test.cpp
    Core/TrackerLinkPlaces.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/NamedIssueView.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/PaneRowRule.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/TrackerLinkPlaces.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerLinkGesturePure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerWebAddressPure.cpp"
    # PR4 follow-up — pure helper ComputeGitHubFetchPlan deciding repo-scoped vs
    # cross-repo fetch + the empty-config fallback warning. Pure TU (no cpr).
    Core/GitHubFetchPlan.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubFetchPlan.cpp"
    # PR12 — pure-logic JSON → CachedTicket mapping (PR detection, status
    # encoding, [PR] summary prefix) + per-PR field enrichment helper. Split
    # out of GitHubIssueSearch.cpp (which pulls cpr) so doctest can link it
    # without HTTP.
    Core/GitHubIssueSearchMapping.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubIssueSearchMapping.cpp"
    # issue-comments PR-A — pure JSON array → TrackerIssueComment mapping, split
    # out of GitHubClient.cpp (which pulls cpr). GitHubCommentMappingPure.cpp
    # depends on ParseIso8601ToUnixSec from GitHubClientHelpers.cpp (already
    # linked above), so no extra dep beyond the mapping TU itself.
    Core/GitHubCommentMappingPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubCommentMappingPure.cpp"
    # issue-comments PR-B — pure Jira comment-node array → TrackerIssueComment
    # mapping, split out of JiraIssueSearch.cpp (which pulls cpr). Reuses
    # ParseCommentAuthor / AdfBodyToPlainText (TrackerFieldValueParser_CommentsAdf.cpp) +
    # ParseIso8601ToUnixSec (GitHubClientHelpers.cpp) + MarkdownConvert::AdfToMarkdown
    # (MarkdownConvert.cpp, the ADF body → Markdown) — all linked elsewhere in this target.
    Core/JiraCommentMappingPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraCommentMappingPure.cpp"
    # Comments-cell tooltip blob — the ONE shared formatter behind fieldValues["comment"]
    # (ParseComments delegation, the lazy first-hover fetch and the modal post-back all
    # converge here). Pure — no I/O, no Logger.
    Core/CommentBlobFormatPure.test.cpp
    Core/PublishedSnapshot.test.cpp
    Core/SerialTaskQueue.test.cpp
    Core/LaunchClaim.test.cpp
    Core/BulkImportStatusPure.test.cpp
    Core/LazyEnrichmentCarryForwardPure.test.cpp
    Core/SmatchetCommentsModalSeedPure.test.cpp
    Core/LearnedWorkflowPure.test.cpp
    Core/StatusComboOptionsPure.test.cpp
    Core/IssueTransitionsCacheService.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/CommentBlobFormatPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/CommentHtmlPure.cpp"
    Core/CommentHtmlPure.test.cpp
    Core/OfflineFirstPure.test.cpp
    Core/DraftStore.test.cpp
    Core/KeyedLookupCache.test.cpp
    Core/CatalogOfflinePolicyPure.test.cpp
    Core/FieldOptionsJsonPure.test.cpp
    Core/LookupPayloadsPure.test.cpp
    Core/ProjectComponentsCacheService.test.cpp
    Core/LabelListCacheService.test.cpp
    Core/ProjectListLookup.test.cpp
    Core/KnownJiraProjects.test.cpp
    Core/AttachmentCachePure.test.cpp
    Core/AttachmentOpenPolicyPure.test.cpp
    Core/AttachmentUncachedStore.test.cpp
    Core/AttachmentDiskCache.test.cpp
    # input-ux-w3-attachments-drop-paste S2 — staging store decisions + file work.
    Core/AttachmentStagingPure.test.cpp
    Core/AttachmentStagingStore.test.cpp
    # S5 — the staging tickets behind IAppAttachmentStaging.
    Core/AttachmentStagingTickets.test.cpp
    Core/CappedBodyAccumulator.test.cpp
    Core/StartupTimeline.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/StartupTimeline.cpp"
    Core/TrackerIssueReaderDefaults.test.cpp
    Core/TrackerIssueMutationsDefaults.test.cpp
    # error-message-quality-pass — pure Jira error-body extractor (errorMessages[]/errors{}
    # → joined message, bounded parse, never the raw body). Jira counterpart of
    # ExtractLinearErrorMessage; used by every JiraIssueMutation failure path.
    Core/JiraErrorMessagePure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraErrorMessagePure.cpp"
    # issue-comments PR-C — pure JSON array → TrackerIssueComment mapping, split
    # out of PlaneClient.cpp (which pulls cpr). PlaneCommentMappingPure.cpp depends
    # on JsonGetStringIfString (TrackerFieldValueParser.cpp) + ParseIso8601ToUnixSec
    # (GitHubClientHelpers.cpp), both already linked into this target above.
    Core/PlaneCommentMappingPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneCommentMappingPure.cpp"
    # Slice 1 of deterministic-jira-test-backend — pure
    # Jira JSON → CachedTicket mapper + field-list builder extracted from
    # JiraIssueSearch.cpp (which pulls cpr). Same pure-seam shape as the
    # Plane and GitHub splits above.
    Core/JiraIssueMappingPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraIssueMappingPure.cpp"
    # parent-issue-hierarchy — pure parent-key / depth / story-group-order / ancestor
    # helpers shared by the grid projection + the sync-time missing-parent fetch.
    Core/ParentHierarchyPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/ParentHierarchyPure.cpp"
    # PR A6 (function-size-compliance) — pure editmeta field-editability decision
    # extracted from JiraUserAndMeta.cpp::FetchIssueEditMeta (which pulls cpr), to
    # bring that fn under the 30-branch cap. Same pure-seam shape as the mappers.
    Core/JiraEditMetaPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraEditMetaPure.cpp"
    # Slice 2 of deterministic-jira-test-backend — Jira
    # fixture parser + FakeTrackerClient configurator. Exercises LoadFromString,
    # jiraSearchPages round-trip through AppendCachedTicketFromJiraSearchIssue,
    # multi-fetch sequencing, and mutation reply queues.
    Core/JiraFakeTrackerFixture.test.cpp
    "${CMAKE_SOURCE_DIR}/tests/support/JiraFakeTrackerFixture.cpp"
    # Slice 1 of docs/design/autonomous-debugging-no-creds.md — fixture-driven
    # GitHub mapping coverage (basic mapping / PR-vs-issue filter / assignee +
    # state + labels / pagination boundary). Reuses GitHubIssueSearchMapping.cpp
    # (already linked above for GitHubIssueSearchMapping.test.cpp).
    Core/GitHubIssueMappingPure.test.cpp
    # Slice 2 of docs/design/autonomous-debugging-no-creds.md — pure Plane
    # JSON → CachedTicket mapper extracted out of PlaneIssueSearch.cpp (which
    # pulls cpr). Same shape as the GitHub PR12 split above.
    Core/PlaneIssueMappingPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneIssueMappingPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneListQuery.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneHistoryPure.cpp"
    # Fixture backends: the shared fixture loader's read/parse caps and the shared fixture factory.
    # The mappers they call (Linear / Plane / GitHub) are already linked above.
    Core/TrackerFixtureBackends.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFixtureBackendBase.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearFixtureBackend.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneFixtureBackend.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubFixtureBackend.cpp"
    # Monoliths Phase A (decompose-top-20-monoliths.md) — pure Plane field-catalog
    # property → TrackerField mapper extracted out of PlaneFieldCatalog.cpp (which
    # pulls cpr). Same pure-seam shape as PlaneIssueMappingPure above.
    Core/PlaneFieldCatalogPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneFieldCatalogPure.cpp"
    # BACKLOG_CODE_REVIEW.md §C4 — pure Plane custom-property (properties.<uuid>)
    # serializer consumed by PlaneClient::BuildCreatePayload. Same pure-seam shape as
    # PlaneFieldCatalogPure above; its only production dep (TrackerFieldPayloadPure.cpp)
    # is already linked in this rig.
    Core/PlaneCustomPropertyPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneCustomPropertyPure.cpp"
    Core/MarkdownLanguageDefinition.test.cpp
    # MarkdownLanguageDefinition.test.cpp exercises the LD static factories
    # declared in TextEditor.h and defined in the vendored ImGuiColorTextEdit
    # TU. Link it into the test rig so the symbols resolve.
    "${CMAKE_SOURCE_DIR}/Source/Core/ThirdParty/ImGuiColorTextEdit/TextEditor.cpp"
    # Input UX audit #105 — TextEditor::ReplaceTextBeforeCaret records one undo step
    # (Lua console autocomplete accept). Uses the TextEditor.cpp linked just above.
    Core/TextEditorReplaceBeforeCaret.test.cpp
    # code-syntax-coloring-and-tooltips § Slice 1 — CodeColorView substrate.
    # The .cpp is auto-globbed into CORE_SOURCES by the root CMakeLists but
    # the test rig links a curated subset of Source/Core/src/*.cpp, so the
    # CodeColorView TU has to be named here. SmatchetTheme.cpp + TextEditor.cpp
    # already linked above. `DrawColoredCppText` symbol resolves via the
    # pre-existing local stub in `Core/MarkdownPreviewPlan.test.cpp`
    # (the same stub that lets MarkdownPreviewRender link without pulling
    # SmatchetImGuiFonts/CppSyntaxHighlight). CodeColorView's Tokenize tests
    # never exercise the C++/C `DrawColoredCppText` delegation path, so the
    # stub is sufficient.
    Core/CodeColorViewLang.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/CodeColorView.cpp"
    # Slice 4 — pure-logic coverage of SelectableText::GetSelectedText
    # (doc-order range walk + reverse normalisation + block-boundary
    # newline insertion). Constructs a synthetic Context directly so no
    # ImGui context is required.
    # funcsize decomposition — pure list-navigation / completion-resolution
    # helpers split out of TrackerQueryAcp_InputTextCallback (no ImGui dep).
    Core/AutocompleteListNav.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetAutocompleteUi_detail.cpp"
    Core/SelectableTextRun.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SelectableTextRun.cpp"
    # funcsize decomposition — pure geometry / selection-math helpers split out
    # of SelectableTextRun::End (bounding box, point-in-segment, segment-span).
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SelectableTextRun_detail.cpp"
    # Function-size compliance PR A9-A10 — pure byte-level image-dimension parser
    # extracted from SmatchetAttachmentPreviewUi.cpp's ParseImageDimensions. No
    # ImGui / file-I/O dependency; parses untrusted header bytes, so the test
    # pins every signature/bounds/offset/endianness path (PNG/GIF/WEBP/JPEG).
    Core/ParseImageDimensions.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/ImageDimensionsPure.cpp"
    # input-ux-w3-attachments-drop-paste S4 — clipboard attachment parsers (DIB header table, pixel
    # conversion, PNG gate, CF_HDROP list, strict UTF-16, paste route) and the real Win32 source: one
    # serialized case writes CF_DIB / CF_HDROP / text with SetClipboardData and reads them back (the
    # file is empty off Windows). Needs windowscodecs + ole32 (WIC PNG encode), linked below.
    Core/ClipboardImagePure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/ClipboardImagePure.cpp"
    Core/Win32ClipboardAttachments.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Win32ClipboardAttachments.cpp"
    # funcsize decomposition of drawAttachmentPreviewWindow — header-only pure
    # layout/classification helpers (fit-math + card-label/status chains). No
    # ImGui / file-I/O; mirrors the inline branches the monolith shipped.
    Core/AttachmentPreviewLayoutPure.test.cpp
    # funcsize decomposition of SmatchetDrawMcpServerPanel — header-only pure
    # diagnostics-text builder (BuildMcpServerInfoText). No ImGui / AppController;
    # takes TrackerConfig + a nullable McpServerStatus snapshot. ConfigManager.cpp
    # is already linked for the TrackerConfig definition.
    Core/McpServerInfoTextPure.test.cpp
    # Perf Opt 1 + Opt B — BuildPlan / HashContent / PreviewPlan API surface.
    # Pure-logic only (the ImGui-side render is bucket E). Links the same
    # MarkdownPreviewRender.cpp the production targets compile.
    Core/MarkdownPreviewPlan.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/MarkdownPreviewRender.cpp"
    Core/SubprocessCapturePure.test.cpp
    Core/SubprocessCapture.test.cpp
    # Where a program named without a folder may be started from on Windows: never the current directory (#3157).
    Core/ExecutableSearchPure.test.cpp
    # The memory one image decode may take, whatever its data inflates to (#3059).
    Core/ImageDecodeBudget.test.cpp
    # Which documents the Plan Docs viewer lists (#3260), and reading one with a non-ASCII path (#3262).
    Core/PlanDocIndex.test.cpp
    # Android: bringing the drawing surface back on a context lost in the background (#3142).
    Core/SurfaceBringUpPure.test.cpp
    # Android: which touch events go to the touch router and which stay with ImGui's backend.
    Core/AndroidTouchRoutePure.test.cpp
    Core/MobileBackPure.test.cpp
    # Unreal overlay: the characters a WM_CHAR stream types (#3286).
    Core/UnrealTextInputPure.test.cpp
    # Detached-spawn handle isolation (infra 2026-12-11-bucket-e-timeout-520-does-not-bound-
    # spawn-child): the child inherits only its stdio, never the parent's capture pipe.
    Core/ChildProcessSpawn.test.cpp
    # An environment value reaches Core as UTF-8 (EnvUtil.h).
    Core/EnvUtil.test.cpp
    # The strict and the lossy UTF-8 / UTF-16 conversion, the path of the running program, and three kinds of file that
    # are opened by a UTF-8 path (the last two in header-only helpers of the standalone app and the Whisper plugin).
    Core/Win32Text.test.cpp
    Core/ExecutablePath.test.cpp
    Core/BulkTicketsFile.test.cpp
    Core/CliSpawnLog.test.cpp
    Core/WavFileRead.test.cpp
    # Wide-char argv quoting for the p4v/p4vc launcher — canonical
    # CommandLineToArgvW backslash-run doubling (trailing-backslash + embedded-
    # quote injection fix). Header-only pure helper, no production .cpp to link.
    Core/P4vLaunchArgQuotePure.test.cpp
    # The launcher's App Paths lookup and the open-file dialog's options. Bodies under _WIN32 (empty elsewhere).
    # P4vLaunch.cpp opens links through the stand-in in MarkdownPreviewPlan.test.cpp.
    Core/P4vLaunchAppPaths.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/P4vLaunch.cpp"
    Core/Win32PickFiles.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Win32PickFiles.cpp"
    # Shared http/https/mailto policy for every link handed to the OS open verb (Markdown preview,
    # AppController::OpenUrl, Unreal host callback). Header-only pure helper, no production .cpp to link.
    Core/ExternalUrlPolicyPure.test.cpp
    # The xdg-open / open launcher AttachmentAppUpdateService.cpp (linked below) starts viewers through.
    Core/SystemOpener.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/SystemOpener.cpp"
    # Comments-modal generation-token stale-guard (monotonic Gen across opens +
    # post-refetch supersession). Header-only pure helper, no production .cpp to link.
    Core/SmatchetCommentsModalGenPure.test.cpp
    # Issue #2044 — Preferences → General → Storage snapshot invalidation predicate (replaces the
    # per-frame marker-file stat + parse). Header-only pure helper, no production .cpp to link.
    Core/SmatchetStorageSnapshotPure.test.cpp
    # Issue #2043 — worklog Save validation + in-flight duplicate-submit gate (the pure half of
    # the now-async HandleWorklogSave). Links the already-listed TrackerFieldValueParser_Duration.cpp +
    # CompactDateFormat.cpp that ParseWorkDurationToSeconds / TryParseJiraDateTime live in.
    Core/SmatchetWorklogSubmitPure.test.cpp
    # The shared text field's rules (Ui/SmatchetInputPure.h). Header-only pure helper, no production .cpp to link.
    Core/SmatchetInputPure.test.cpp
    # The dialog keys: Esc, caret, confirm and mute rules, Zen mode's Esc Esc (Ui/DialogKeysPure.h).
    # Header-only pure helper, no production .cpp to link.
    Core/DialogKeysPure.test.cpp
    # Issue #1925 — kick / latch / staleness gates for the single-slot async loads that
    # replaced the UI-thread reads in SmatchetPlanDocViewerUi + SmatchetAttachmentPreviewUi.
    # Header-only pure helper, no production .cpp to link.
    Core/AsyncLoadGatePure.test.cpp
    # One-line grid-cell preview picker — first line with VISIBLE content, so a
    # value opening with a blank line (GitHub issue bodies routinely do) no longer
    # draws an empty cell. Header-only pure helper, no production .cpp to link.
    Core/FieldPreviewLinePure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/SubprocessCapturePure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/SubprocessCapture.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/ChildProcessSpawn.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Platform/Win32Text.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Platform/ExecutablePath.cpp"
    Plugins/Mcp/McpRequestParser.test.cpp
    Plugins/Mcp/McpEnvelope.test.cpp
    Plugins/Mcp/McpToolSchemas.test.cpp
    Plugins/Mcp/McpDispatch.test.cpp
    Plugins/Mcp/McpHostOrigin.test.cpp
    Plugins/Mcp/McpRateLimit.test.cpp
    Plugins/Mcp/McpAuthFailureLimit.test.cpp
    Core/ExclusiveListenSocket.test.cpp
    Core/SecureRandom.test.cpp
    Core/P4ArgumentPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/SecureRandom.cpp"
    Plugins/LuaConsole/LuaAutocompletePure.test.cpp
    Plugins/LuaConsole/LuaConsoleSelection.test.cpp
    Plugins/LuaConsole/LuaConsoleSelectionByPath.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Plugins/Mcp/McpJsonRpcPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/CallstackParser.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/P4AnnotateParse.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerLabelsPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerLabelListPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerDateTimePure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParseExplain.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParseExplainText.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerInputNormalisePure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JqlQueryValidatePure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/TicketFieldEditorLongTextPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/TicketGridDurationSortPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/TicketGridSortPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/TicketGridFilterPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/SemanticVersionPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerGridFieldDisplayPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JqlSuggestEnginePure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JqlUserDisplayPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneQuerySuggestEnginePure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/MergeWatchNotifyPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldDisplayTextPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldPayloadPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldCatalogPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JqlProjectScope.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/TextMerge.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParser.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParser_Options.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParser_CommentsAdf.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParser_Changelog.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueParser_Duration.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldValueUtils.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/IssueDraft.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/IssueCreatePipeline.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/IssueCreatePipelineHelpers.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldPayload.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/CompactDateFormat.cpp"
    # Pure half of CompactDateFormat (TryParseJiraDateTime / FormatJiraDateOrDateTimeForApi),
    # split out for the ImGui-free TSan rig; this rig links both halves (CompactDateFormat.cpp
    # above keeps the display path) and TrackerFieldPayloadPure.cpp calls the pure fns.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/CompactDateFormatPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/UiPerfMonitor.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/MarkdownConvert.cpp"
    # MarkdownConvert god-file split (god-file-splits plan): companion engine TUs the
    # spine delegates to (md_detail::). Pure md4c/json/Logger — no ImGui, links in this rig.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/MarkdownToAdf.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/MarkdownToHtml.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AdfToMarkdown.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/MarkdownLostFormatting.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_Lookup.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_Tickets.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_LeftViewHistory.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_PendingActions.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_PendingQueues.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_QueueDiscards.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_Salvage.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_SchemaShape.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_Retention.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheLocationMigration.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_QueueCarryOver.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheQueueCopy.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheOlderFile.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheQueueLedger.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/DraftStore.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LocalCacheManager_CacheIdentity.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/BackendAuditTrail.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/FieldEditAuditSource.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Logger.cpp"
    # chat_persist worker (Core/SmatchetChatPersistWorker.test.cpp). Self-gates on SMATCHET_WITH_AI;
    # needs only LocalCacheManager + the header-only MainThreadDispatcher, both linked here.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/SmatchetChatPersistWorker.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager.cpp"
    # ConfigManager god-file split (god-file-splits plan): companion Save/Load/Secret TUs.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Save.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Load.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/JiraBackendInstancesPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/CacheBackendKeyPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Secrets.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_LinearAccounts.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_FileTransaction.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_OtherInstance.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_JiraSites.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Overrides.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_PathUtils.cpp"
    # C5 — ScopedFileLock moved out of ConfigManager_PathUtils.cpp into the layer-0
    # FileIo module; both the Config writers and BackendAuditTrail resolve it here.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/FileIo.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Views.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Reload.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/SavedViewsSession.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ToolbarConfig.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/ConfigSaveWorker.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigTempSweep.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/RecentSelections.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetTheme.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/TicketSyncService.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/HeldRowSend.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/TrackerAccountService.cpp"
    # EditMetaCacheService (AppController god-object decomposition Phase 1). Pulls
    # GridLiveContext / ConfigManager / TrackerFieldValueUtils / TrackerFieldValueParser /
    # ProjectResolver (ExtractIssueKeyPrefix) — all already linked into this target. cpr/ImGui/
    # SQLite-free; Core/EditMetaCacheService.test.cpp drives it via header-only fakes.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/EditMetaCacheService.cpp"
    # FieldEditPipelineService (AppController god-object decomposition Phase 2). Pulls
    # EditMetaCacheService (above) + the audit pair (BackendAuditTrail / FieldEditAuditSource,
    # already linked above for OfflineQueueService) + ConfigManager + TrackerFieldValueUtils /
    # TrackerFieldSchema — all already in this target. cpr/ImGui/SQLite-free;
    # Core/FieldEditPipelineService.test.cpp drives it via header-only fakes.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/FieldEditPipelineService.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/FieldEditBulkCommit.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/IssueTransitionsCacheService.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/LearnedWorkflowPure.cpp"
    # Offline lookups (offline-first S11): the lookup payload codecs (EditMetaCacheService, the
    # component cache, FieldCatalogCache's option codec) + the per-project component cache service;
    # the saved project list behind the project picker (S12).
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LookupPayloadsPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/FieldOptionsJsonPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/ProjectComponentsCacheService.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/LabelListCacheService.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/ProjectListLookup.cpp"
    # Which configured Jira site has which project, for bare issue keys (work item 02, design C10).
    "${CMAKE_SOURCE_DIR}/Source/Core/src/KnownJiraProjects.cpp"
    # ConnectivityMonitorService (AppController god-object decomposition Phase 3). Pulls
    # ConfigManager + ITrackerConnectivity (header-only) + RedactHttpBodyForLog / ResolveSslConfig
    # (TrackerHttpPure.cpp / TrackerHttpUtils.cpp, both already linked into this target). cpr/ImGui/
    # SQLite-free; Core/ConnectivityMonitorService.test.cpp drives it via header-only fakes.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/ConnectivityMonitorService.cpp"
    # LuaScriptLibraryService (AppController decomposition): ConfigManager + LuaScriptConsent (header-only).
    "${CMAKE_SOURCE_DIR}/Source/Core/src/LuaScriptLibraryService.cpp"
    # AttachmentAppUpdateService (AppController god-object decomposition Phase 4). Pulls <cpr/cpr.h>
    # (attachment download + GitHub update query) + ConfigManager + BuildTrackerBasicAuthHeader
    # (TrackerHttpUtils.cpp, linked just below) + AttachmentMimeUtils (header-only) + nlohmann. The
    # cpr dependency is why this TU is linked ONLY into this cpr-linked rig (not the TSan / pure-sync
    # rigs); Core/AttachmentAppUpdateService.test.cpp drives it via the header-only fake.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AttachmentAppUpdateService.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/AttachmentCachePure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence/AttachmentDiskCache.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AttachmentUncachedStore.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AttachmentStagingPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AttachmentStagingStore.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AttachmentStagingTickets.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerHttpUtils.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerHttpPure.cpp"
    # Slice D of docs/plans/http-fault-injection.md — the retry+classify engine
    # (TrackerHttpRequestWithRetry / ClassifyTrackerResponse). Wired live into the
    # TrackerXxxLogged helper bodies in TrackerHttpUtils.cpp (D3), so the rig must link
    # it or TrackerHttpUtils.cpp's now-live retry calls are unresolved symbols.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerHttpClient.cpp"
    # Pure unit coverage of the retry+classify engine: ClassifyTrackerResponse status
    # mapping, retry-recovers / exhaustion-count / POST-predicate-stops semantics via
    # stateful requestFn lambdas (no socket). No extra production TU.
    Core/TrackerHttpRetry.test.cpp
    # DR30 — tracker error paths route raw response bodies through RedactHttpBodyForLog
    # before logging, so a 401/403 body reflecting Authorization / x-api-key can't leak.
    Core/TrackerHttpRedact.test.cpp
    # Integration coverage of the live D3 wiring: drives TrackerGet/Post/PutLogged at a
    # scripted httplib loopback (JiraCatalogHttpFixture) and asserts retry counts prove
    # GET/PUT retry-on-5xx while POST is single-shot (Transport-only). Needs only
    # TrackerHttpUtils.cpp + TrackerHttpClient.cpp + cpr + fixture (all already linked).
    Core/TrackerHttpFaults.test.cpp
    # PR-20 (backlog-pr-roadmap) — tracker-redirect-no-follow-regression-test. SECURITY
    # regression for MakeTrackerRedirectPolicy (TrackerHttpUtils.cpp, H4/E2): asserts the
    # policy object is configured follow=false / cont_send_cred=false AND drives a real
    # tracker GET against an in-process loopback server that 302s to a DIFFERENT host:port,
    # proving the redirect is NOT followed and the Authorization header (API token) never
    # reaches the cross-host target. Needs only TrackerHttpUtils.cpp + TrackerHttpClient.cpp
    # + cpr + httplib (all already linked); the recording loopback server is in-file.
    Core/TrackerRedirectNoFollow.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/NetworkUsageTracker.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/OfflineQueueService.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/PendingActionQueueService.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/QueuedRowDiscards.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/PendingActionPolicyPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/AnnotateContextCommentPure.cpp"
    # ticket-change-monitor S1a (docs/plans/ticket-change-monitor.md) — three
    # backend-agnostic pure helpers behind the per-pane change monitor, each unit-tested
    # bucket-A with no backend / pane / toast manager. CachedTicketTypes.h-only (no
    # cpr/SQLite/ImGui), so the doctest rig links the two .cpp directly:
    #   * TicketChangeDiffPure — salient-field snapshot differ + toast formatter (has .cpp)
    #   * JqlChangedSincePure  — relative-JQL window wrap + absolute ISO since (has .cpp)
    #   * MembershipDiffPure   — tracked-set add/remove set-diff (header-only, no .cpp)
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/TicketChangeDiffPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync/JqlChangedSincePure.cpp"
    Core/TicketChangeDiffPure.test.cpp
    # ticket-change-monitor S1c-2 — ResolveSalientRoster (the item-1 residual: maps the fixed
    # canonical salient roster onto a pane's field catalog by family -> SchemaSystem -> exact-name
    # precedence). Lives in the already-listed TicketChangeDiffPure.cpp; pure (TrackerField only).
    Core/ResolveSalientRoster.test.cpp
    Core/JqlChangedSincePure.test.cpp
    Core/MembershipDiffPure.test.cpp
    # ticket-change-monitor S1b — Jira-private changelog-delta parser (issue `expand=changelog`
    # JSON -> attributed salient TicketChangeSummary). Pure: only nlohmann/json + the header-only
    # TicketChangeDiffPure structs (no JiraClient/cpr), so it links in this pure block.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraChangelogDeltaPure.cpp"
    Core/JiraChangelogDeltaPure.test.cpp
    # dev-onboarding-first-run-quickstart slice 2 — first-run tracker-setup decisions
    # (NeedsSetup / CredentialFieldsComplete / CredentialFingerprint). Pure: delegates the
    # per-backend required-field table to ConfigManager::BackendCredentialsPresent, which
    # lives in ConfigManager_Views.cpp (already listed in this block).
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerSetupPure.cpp"
    Core/TrackerSetupPure.test.cpp
    # Tracker-type -> backend ordinal (Tracker/TrackerBackendKind.h, header-only): the single
    # case-insensitive rule the Preferences combo and DefaultTrackerBackendFactory both follow.
    # The UI used to keep a weaker two-spelling copy, so a hand-edited "Github" drew the Jira
    # credential rows while the factory built a GitHubClient.
    Core/TrackerBackendKind.test.cpp
    # Per-backend new-issue inherit list (Tracker/NewIssueInheritFields.h, header-only): the one
    # rule the grid header, the inactive-row cell and the offline create path all follow. Each
    # used to carry its own exact-match ternary, so a hand-edited "plane" inherited the JIRA list
    # on all three. Also pins the known GitHub gap — NewIssueInheritFieldIdsGitHub is saved by the
    # Preferences UI but read by no draft path, so a future fix must update the test, not drift.
    Core/NewIssueInheritFields.test.cpp
    # About-icon failure latch (Ui/AboutIconLatchPure.h, header-only): decode failures latch for the
    # session, upload failures stay retryable because the texture cache refuses while the renderer
    # has not yet advertised texture support. Latching both left a glyph-only icon for the session.
    Core/AboutIconLatch.test.cpp
    # ticket-change-monitor S1c-1 — pure poll gate (PaneSyncKickPolicy.h ShouldPollForChanges,
    # header-only) + the tickets.monitor decision helper and its config interval clamp (the
    # latter round-trips through ConfigManager, already linked in this pure block).
    Core/ShouldPollForChanges.test.cpp
    # delta-sync Phase 1 — "updated" stamp parser/comparator (Sync/RemoteVersionPure.h, header-only):
    # a change-probe row provably older than the resident row never replaces it.
    Core/RemoteVersionPure.test.cpp
    # delta-sync Phase 2 - the pure rules stored beside each cached row (TicketSyncMeta.h, header-only)
    # and the ticket_sync_meta table's SQLite specifics (reopen, delete-with-row, site re-key).
    Core/TicketSyncMeta.test.cpp
    # delta-sync Phase 3 - the pure strategy / fetch-set / full-fetch-threshold decisions (Sync/DeltaSyncPure.h).
    Core/DeltaSyncPure.test.cpp
    # delta-sync review follow-ups - the apply drain's per-session id -> index map and version-move report
    # (Sync/ActiveRowMergePure.h) and the local-cache refresh ordering gate (Sync/LocalRefreshGatePure.h).
    Core/ActiveRowMerge.test.cpp
    # delta-sync Phase 7 - when a saved lookup row may be served without a live fetch (Sync/LookupFreshnessPure.h).
    Core/LookupFreshnessPure.test.cpp
    # delta-sync follow-up - the saved field catalog is restored off the UI thread (Sync/CatalogRestorePure.h).
    Core/CatalogRestorePure.test.cpp
    # The project a grid pane's own field catalog is scoped to, from the pane's resolved view (PaneCatalogScopePure.h).
    Core/PaneCatalogScopePure.test.cpp
    # delta-sync follow-up - the cache recreate outcome and its refusal wording (Sync/CacheRecreateReportPure.h).
    Core/CacheRecreateReportPure.test.cpp
    # delta-sync follow-up - the pending-edit overlay of the grid, built from the queue snapshots (Sync/PendingOverlayPure.h).
    Core/PendingOverlayPure.test.cpp
    # delta-sync follow-up - the bounded, expiring memory of the keys a tracker refused on a delta attempt.
    Core/RefusedKeysPure.test.cpp
    # delta-sync follow-up - a stale cached-projects read must not bring a forgotten project back.
    Core/CachedProjectsPure.test.cpp
    Core/LocalCacheTicketSyncMeta.test.cpp
    Core/CacheRetentionPolicyPure.test.cpp
    Core/LocalCacheRetention.test.cpp
    Core/LocalCacheVacuum.test.cpp
    Core/TicketsMonitorCommand.test.cpp
    # ticket-change-monitor S2 — toast-manager history ring (Ui/ToastHistoryPure.h, header-only):
    # bounded oldest-first eviction + RowAction retention, the core of SmatchetToastManager::Push's
    # new history record. Pure STL (no ImGui), so it links in this pure block.
    Core/ToastHistoryPure.test.cpp
    # bulk-edit-rows P1 — pure job core of "set one field on N selected rows" (Ui/BulkFieldEditPure.h):
    # Add / Remove merge, summary counts, mixed-value label, confirm threshold, ADR-0016 scalar-base capture.
    # ImGui-free; the TU depends on StringUtil.h, the field schema header, TrackerFieldValueUtils and
    # TrackerLabelsPure (both already linked into SmatchetTests).
    Core/BulkFieldEditPure.test.cpp
    Core/BulkPickDropdownPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/BulkFieldEditPure.cpp"
    # One edit per closed tick-box dropdown of a grid cell (GridListEdit.h). ImGui-free.
    Core/GridListEdit.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/GridListEdit.cpp"
    # What one pasted grid cell writes (Ui/GridPastePure.h, input UX Wave 3): option lookup, date and duration
    # reading, the exact dates of this app's own copy. ImGui-free; its deps (BulkFieldEditPure, the parse-explain
    # and payload TUs, CompactDateFormatPure) are already linked into SmatchetTests.
    Core/GridPastePure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/GridPastePure.cpp"
    # The OS file-drop seam's routing (Ui/FileDropRoutingPure.h, input UX Wave 3 attachments S6): rect edges, the
    # top-window and modal rules, the one-frame wait, first claimant wins, the unclaimed fallback. ImGui-free.
    Core/FileDropRoutingPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/FileDropRoutingPure.cpp"
    # Work item 02 — pure helpers for OS drops (DroppedTextPure.h): drop kind, drop effect (never
    # move), the bounded UTF-16 text decode, the split of a dropped entry list into paths and
    # link text. ClipboardImagePure.cpp / ImageDimensionsPure.cpp are already linked above.
    Core/DroppedTextPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/DroppedTextPure.cpp"
    # The standalone window's OLE drop target (Win32FileDropTarget.h, attachments S6b), driven through a synthetic
    # IDataObject on a hidden window. Body under _WIN32 (empty elsewhere); ole32 / shell32 / advapi32 come from the
    # MSVC default libraries, so no link line changes. It parses through ClipboardImagePure.cpp, listed above.
    Core/Win32FileDropTarget.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Win32FileDropTarget.cpp"
    # UX-critique triple-check — live-toast stack bound (SmatchetToastManager::Push evicts
    # oldest past MaxLiveToasts(); sticky error toasts never expire so the bound is load-
    # bearing). Push/LiveCount never touch ImGui; SmatchetToast.cpp already links here.
    Core/ToastManagerLiveCap.test.cpp
    # ticket-change-monitor S3 — Notification Center row formatting (Ui/NotificationCenterPure.h,
    # header-only): severity tag + UTC HH:MM:SS timestamp. Pure STL (no ImGui); the window body
    # that consumes it is bucket-E (tests/ui/notification_center.test.cpp).
    Core/NotificationCenterPure.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Views.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetToast.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/SmatchetLocalization.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AiSseParser.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AiNdjsonParser.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AiClientFactory.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AiErrorRedact.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AiEndpointSanitize.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AiPrefsTestConnectionPure.cpp"
    # AiPrefsValidator.cpp now routes base-URL checks through EndpointPolicyForProvider
    # (security audit Item B); its TU lives here, so the doctest link needs it too.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AiEndpointPolicy.cpp"
    # Shared provider->AiClientConfig seam (key sanitizer + endpoint consent gate)
    # consumed by the controller and the debug ai.* commands (audit B4/P4).
    Core/AiRequestBuilder.test.cpp
    # ai.dump-request wire builders — single-source wrappers over the client
    # BuildChatBody/URL resolvers (links the same 3 client TUs below).
    Core/AiWireIntrospect.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AiRequestBuilder.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/OpenAiClient.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AnthropicClient.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/OllamaClient.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/OllamaStreamError.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AgentsMdLoader.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AiContextBuilder.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AiModelCatalog.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/AiPrefsValidator.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Standalone/CliArgCoercion.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Standalone/CliExitCodes.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Standalone/CliSpawnExit.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Standalone/CliEnvelope.cpp"
    # Natural-order key/issuekey sort — exercises CompareIssueKeyNatural
    # (inline in StringUtil.h) which CompareFieldValuesForSort dispatches to.
    Core/TicketGridModelKeySort.test.cpp
    # Legacy `comment` grid-field-id canonicalization (#1291) — exercises
    # CanonicalizeGridFieldId (inline in StringUtil.h) which
    # TicketGridColumnsBuilder::Build folds each saved view field id through.
    Core/GridFieldIdCanonical.test.cpp
    # ASCII-case helpers ToLowerAsciiCopy / ToUpperAsciiCopy (inline in StringUtil.h).
    # gate-blind-spot-sweep Slice 2 folded NINE re-rolled per-TU copies onto these, so a
    # regression here now breaks nine TUs at once — including McpJsonRpcPure's origin/host
    # allow-listing and ModelDownloadPolicy's download-domain check, both of which compare
    # lowercased hosts. Header-only; no production .cpp to link.
    Core/StringUtilAsciiCase.test.cpp
    Core/StringUtilTrim.test.cpp
    # Function-size decomposition (PR A7-A8) — deterministic dispatch coverage for
    # FormatCompactJiraDateForDisplay (parse-failure passthrough + absolute_iso /
    # absolute_friendly). CompactDateFormat.cpp is already linked above (line ~233).
    Core/CompactDateFormat.test.cpp
    # PR #880 product bug-fix sweep — pure relocations extracted so the coverage-delta
    # gate has meaningful unit deltas. Both are header-only inline pures (no extra
    # .cpp link): EscapeXmlAttr (#826 XML-attr escaping, "AiXmlAttrEscape.h") and
    # MaskEmailForLog (#820 PII log redaction, "EmailMaskForLog.h").
    Core/XmlAttrEscape.test.cpp
    Core/EmailMask.test.cpp
    # build-quality-velocity-hardening #31 — pure CSV/TSV/JSON import+export surface
    # of IssueTableSerializer. No cpr/AppController/ImGui dep — pure stdlib + nlohmann.
    Core/IssueTableSerializer.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/IssueTableSerializer.cpp"
    # Slice 0 WS2 of docs/plans/multi-grid-tabs.md — real catalog-BUILD
    # coverage closing the test.md P2 (2026-06-01): JiraFakeTrackerFixture injects a
    # pre-built catalog and bypasses FetchFieldCatalog assembly, so the PR #672
    # "components rendered as text" bug class was fixture-invisible. The test drives
    # a real JiraClient at an in-process httplib::Server (loopback, scripted JSON)
    # via tests/support/JiraCatalogHttpFixture.h. Instantiating JiraClient needs the
    # full vtable, so all six Jira implementation TUs link here (JiraActivityFeed
    # joined in user-info-window Slice 3 — it defines the ITrackerActivity virtuals);
    # their deps (cpr, TrackerHttpUtils, TrackerFieldCatalogPure, TrackerFieldPayload,
    # OfflineQueue, BackendAuditTrail, ghc_filesystem) are already in the rig.
    Core/TrackerCatalogBuild.test.cpp
    # BACKLOG_CODE_REVIEW.md §B2 — JiraClient::ProbeReachability HTTP-status→kind
    # characterization, same JiraCatalogHttpFixture loopback + linked JiraClient TUs.
    Core/JiraClientHttp.test.cpp
    # N12 slice 3 — UpdateIssueFields / AddIssueToSprint failure-status→kind classification
    # (the IsRetryable() contract the field-edit offline-queue chain branches on). Same
    # loopback fixture + Jira TUs; cfg-less paths run under TestEnvGuard.
    Core/JiraIssueMutationHttp.test.cpp
    # input-ux-w3-attachments-drop-paste S1 — multipart upload classification + JiraClient attachment
    # upload / list over the same loopback fixture (cfg-less paths under TestEnvGuard).
    Core/JiraAttachmentHttp.test.cpp
    # A Jira client keeps its writes on the site it was built for after the active site changes (#2734).
    Core/JiraClientSiteBinding.test.cpp
    # backend-impl-coverage-recovery (debt.md 2026-06-07) — extend the JiraCatalogHttpFixture
    # pattern to the search / user-meta / comment-worklog paths of the JiraClient impl TUs that
    # entered the coverage denominator largely uncovered (the JiraIssueSearch / JiraUserAndMeta /
    # JiraIssueMutation TUs already linked below). Same loopback fixture; cfg-explicit paths only.
    Core/JiraIssueSearchHttp.test.cpp
    Core/JiraUserAndMetaHttp.test.cpp
    Core/JiraIssueMutationCommentHttp.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraClient.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraIssueSearch.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraIssueMutation.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraUserAndMeta.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraActivityFeed.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerFieldCatalog.cpp"
    # coverage-gap-tier2-backend-shell-fixtures.md Slice 1 — TEST_COVERAGE_GAP_MAP.md Tier 2
    # fixture suites for the two flagged backend HTTP shells, driven at the same in-process
    # httplib loopback as TrackerCatalogBuild.test.cpp. Instantiating PlaneClient needs the
    # full vtable, so all five Plane implementation TUs link here (Jira-block precedent
    # above); their pure/support deps (PlaneIssueMappingPure, PlaneFieldCatalogPure,
    # PlaneCommentMappingPure, PlaneActivityFeedPure, PlaneProjectScope, ProjectResolver,
    # IssueDraft, MarkdownConvert, TrackerHttp*, cpr) are all already in this rig.
    # LinearIssueSearch.cpp is free functions — no LinearClient vtable — and its helper TUs
    # (LinearClientHelpers / LinearIssueMappingPure / LinearQueryFromJql) are linked above.
    Core/PlaneIssueSearchHttp.test.cpp
    # When a refresh of a Plane view may stop early, and when its list counts as complete.
    Core/PlaneRefresh.test.cpp
    Core/PlaneHistoryPure.test.cpp
    # The per-issue half of the Plane activity feed: which failures end the feed and which skip one issue.
    Core/PlaneActivityFeedHttp.test.cpp
    Core/LinearIssueSearchHttp.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneClient.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneIssueSearch.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneNamedIssues.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneIssueMutation.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneFieldCatalog.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneActivityFeed.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearGraphQl.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearIssueSearch.cpp"
    # Slice 2 (same plan) — the GitHub shells. GitHubIssueSearch.cpp is free functions;
    # GitHubClientHttp.test.cpp instantiates GitHubClient, whose vtable spans
    # GitHubClient.cpp + GitHubBrowseUrls.cpp + GitHubActivityFeed.cpp (all linked here). Their pure/support
    # deps (GitHubClientHelpers, GitHubQueryFromJql, GitHubFetchPlan,
    # GitHubIssueSearchMapping, GitHubCommentMappingPure, GitHubActivityFeedPure,
    # GitHubCommitsParse, LabelEditDiffPure, BackendAuditTrail) are all already linked.
    Core/GitHubIssueSearchHttp.test.cpp
    Core/GitHubClientHttp.test.cpp
    # github-tracker-backend.md PR7 — the GitHub WRITE shell (UpdateIssueFields /
    # UpdateField PATCH + label reconcile). cfg-less paths run under TestEnvGuard
    # with the loopback config saved (JiraIssueMutationHttp precedent); the pure
    # plan builder (GitHubMutationPure.cpp) is linked above.
    Core/GitHubIssueMutationHttp.test.cpp
    # The same for Jira Cloud's bulk edit and its background task.
    Core/JiraBulkEditPure.test.cpp
    Core/JiraIssueBulkHttp.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraBulkEditPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraBulkTaskMemory.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/JiraIssueBulkMutation.cpp"
    # The user search and what mention tokens look like on the wire (same rig).
    Core/GitHubPeople.test.cpp
    # Parents and sub-issues (same rig).
    Core/GitHubParents.test.cpp
    # The ticket monitor: changes, what left the view, and why (same rig).
    Core/GitHubRefresh.test.cpp
    # github-projects-v2-fields.md — the projects-v2 GraphQL shell (catalog / items /
    # item-id / field-value mutations) GitHubClient.cpp now links against. Its pure
    # seam (GitHubProjectsV2Pure.cpp) is linked above; the loopback fixture routes
    # /graphql POSTs by request-body content.
    Core/GitHubProjectsV2Http.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubProjectsV2.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubIssueSearch.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubIssueHierarchy.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubHistoryPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubClient.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubBrowseUrls.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubPeople.cpp"
    Core/GitHubNamedIssues.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubNamedIssues.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubActivityFeed.cpp"
    # Gap-map Tier-2 close-out — GitHubCommitsForUser, the last backend HTTP shell
    # outside the rig. Same loopback fixture; its deps (GitHubCommitsParse,
    # VcsSubmission, GitHubClientHelpers, TrackerHttpUtils, cpr) are all linked
    # elsewhere in this target.
    Core/GitHubCommitsHttp.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Vcs/GitHubCommits.cpp"
    # A 200 answer that cannot be read is an error in the GitHub and Jira clients, never "no data".
    Core/TrackerUnreadableAnswer.test.cpp
    # Slice 3 (same plan) — the Plane/Linear WRITE shells (the audit's data-loss class).
    # PlaneIssueMutation.cpp is already linked above (PlaneClient vtable); the LinearClient
    # vtable spans LinearClient.cpp + LinearIssueMutation.cpp (both here). Their deps
    # (LinearMutationPure, LinearClientHelpers, LinearIssueSearch, BackendAuditTrail,
    # MarkdownConvert, PlaneCommentMappingPure) are all already linked. The cfg-less write
    # paths load ConfigManager per request, so these suites run under TestEnvGuard.
    Core/PlaneIssueMutationHttp.test.cpp
    Core/LinearIssueMutationHttp.test.cpp
    # One value for many Linear issues (docs/plans/bulk-edit-one-request.md).
    Core/LinearIssueBatchHttp.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearBatchPure.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearIssueBatchMutation.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/TrackerBulkEditWait.cpp"
    Core/LinearParents.test.cpp
    Core/LinearRefresh.test.cpp
    Core/LinearActivity.test.cpp
    Core/ActivityLookupCancel.test.cpp
    # The user search and what mention tokens look like on the wire (same rig).
    Core/LinearPeople.test.cpp
    Core/TrackerWatch.test.cpp
    # Queues an edit of every field each real client marks editable; the four clients are linked in this block.
    Core/EditableFieldsQueueOffline.test.cpp
    Core/OfflineReplayJiraReread.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearClient.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearNamedIssues.cpp"
    # JiraClientSiteBinding.test.cpp builds its client through the factory; the four clients it names are linked above.
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/DefaultTrackerBackendFactory.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearIssueMutation.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearPeople.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/LinearActivityFeed.cpp"
    Core/UserInfoTargetPure.test.cpp
    # build-quality-velocity-hardening #32 — flaky-test quarantine mechanism self-test.
    # Demonstrates SMATCHET_QUARANTINED_TEST_CASE / SMATCHET_QT_CHECK env-flip behaviour.
    # Header-only (QuarantineTestCase.h in tests/support/); no extra .cpp source.
    Core/FlakySelfTest.test.cpp
    # multi-grid-tabs.md Slice 0 WS1 — characterize-existing seam net pinning
    # single-grid behaviour before the multi-pane refactor. ConfigManager_Views.cpp
    # and Views.cpp are already linked above; no new production TUs.
    Core/ConfigManagerViews.test.cpp
    Core/ViewsClass.test.cpp
    Core/ViewsOtherInstance.test.cpp
    # June 2026 view-create crash fix (Pillar 3) — deferred view-create latch core
    # (ApplyPendingViewCreateCore, inline in SmatchetViewsDashboardUi_detail.h):
    # consume-once apply, unset-latch no-mutation, duplicate-path source survival.
    # Views.cpp / ConfigManager_Views.cpp already linked above; no new production TUs.
    Core/ViewsPendingCreate.test.cpp
    # Work item 02 — Views::AddOrFindInBucket / FindInBucket (a view added without activating it,
    # reused by its query). Views.cpp / ConfigManager_Views.cpp are already linked above.
    Core/ViewsAddOrFindInBucket.test.cpp
    # multi-grid-tabs.md Slice 2 — smatchet_panes.json round-trip + zero-migration
    # default-pane bootstrap (plan item 13) + GridPane per-pane sort-cache isolation
    # (plan items 7/10). ConfigManager_Panes.cpp is the new production TU.
    Core/ConfigManagerPanes.test.cpp
    # smatchet_views.json / smatchet_panes.json that cannot be read (#2898).
    Core/LayoutFileUnreadable.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/ConfigManager_Panes.cpp"
    # PR #962 review fixes — pure pane-request core (close sweep focus-reassignment
    # report, min-1 invariant, "+" duplicate, cross-backend view self-repair gate).
    # The _detail TU is ImGui-free (mirrors SmatchetGridHeaderUi_detail.cpp).
    Core/GridPaneRequests.test.cpp
    # INPUT_UX_AUDIT.md #143-#146 — the tab-key dispatch rules (Ui/PaneKeysPure.h, header-only) and the
    # closed-pane reopen stack (the _detail TU above).
    Core/PaneKeysPure.test.cpp
    # INPUT_UX_AUDIT.md #147-#151, #157 — the app-wide action keys' dispatch rules (Ui/ActionKeysPure.h, header-only).
    Core/ActionKeysPure.test.cpp
    # #3182: the character of a bare shortcut key is not text for the grid (Ui/SpentTypedKeyPure.h, header-only).
    Core/SpentTypedKeyPure.test.cpp
    # pane-backend-picker Slice 1 — PaneAddRequest struct + ApplyPaneAddAndCloseRequestsCore
    # extended for cross-backend: ResolveNewPaneView resolution order + cross-backend
    # branch (no snapshot inherit). The _detail TU is already linked above.
    # Issue #1458 — DecidePaneAddRequest arm-only-on-success credential gate. The pure
    # decision lives in PaneCommands_detail.cpp (ImGui/AppController-free); the handler
    # half (PaneCommands.cpp) pulls the UI session + stays OUT of the rig.
    Core/PaneAddRequest.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetGridPaneWindows_detail.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/PaneCommands_detail.cpp"
    # Issue #2444 — "+ ▾" new-pane picker rows: one per credentialed tracker kind, one per
    # Jira site when there are 2+ sites (the caret was hidden with two Jira sites). Pure; the
    # Jira-instance helpers it calls (JiraBackendInstancesPure.cpp) are already linked above.
    Core/PaneBackendTargets.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/PaneBackendTargetsPure.cpp"
    # window-expand-button.md — pure transition core behind the per-window Expand /
    # Minimize control: save-on-expand, consume-once restore replay, second-expand
    # hand-off, and the closed-while-expanded self-heal. The _detail TU is ImGui-free
    # (mirrors SmatchetGridHeaderUi_detail.cpp); SmatchetWindowExpand.cpp stays OUT.
    Core/WindowExpand.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/SmatchetWindowExpand_detail.cpp"
    # Issue #2058 — bounded retry core for a docked-tab focus request. The latch used to be
    # cleared on the same frame selectDockedTab was called, i.e. before ImGui had created the
    # window, so the first-ever open still came up behind its sibling. Ui/SmatchetFocusRequest.h
    # is header-only and ImGui-free; no extra .cpp link.
    Core/FocusRequestRetry.test.cpp
    # multi-grid-tabs.md Slice 1a — per-pane GridLiveContext bundle: default state,
    # ADR-0012 Backend slot atomic store/load contract, active-ticket publish path.
    # TicketSyncService.cpp (needed by ~GridLiveContext) is already linked above.
    Core/GridLiveContext.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/GridLiveContext.cpp"
    # user-info-window.md Slices 1+2 — pure VCS-feed core: p4 `changes -u` parse
    # (ParseChangesForUserOutput; P4AnnotateParse.cpp already linked above),
    # email→p4-user, p4-date normalisation, day-window cutoff, GitHub commit-list
    # JSON parse, newest-first two-feed merge. GitHubCommitsParse.cpp is the pure
    # parse TU; the cpr/HTTP fetch half (GitHubCommits.cpp) is linked above with
    # GitHubCommitsHttp.test.cpp driving it at the loopback fixture.
    Core/VcsSubmission.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Vcs/VcsSubmission.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Vcs/GitHubCommitsParse.cpp"
    # user-info-window.md Slice 3 — pure activity-feed core: discovery-JQL build,
    # 8h-workday estimate formatting, changelog-JSON -> TrackerActivityEntry mapping,
    # and the CL / issue-key free-text scans behind "add to query". All production
    # TUs (JiraActivityFeed.cpp, P4AnnotateParse.cpp, ProjectResolver.cpp) are
    # already linked above.
    Core/JiraActivityFeed.test.cpp
    # user-info-window.md Slice 4 — pure Plane/GitHub activity-feed cores. The
    # *Pure.cpp TUs hold only the JSON -> TrackerActivityEntry mapping halves; the
    # client halves (PlaneActivityFeed.cpp / GitHubActivityFeed.cpp) pull cpr +
    # the full client TU sets and stay OUT of the rig. GitHubClientHelpers.cpp
    # (FormatGitHubIssueKey) is already linked above.
    Core/PlaneActivityFeed.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneActivityFeedPure.cpp"
    Core/GitHubActivityFeed.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/GitHubActivityFeedPure.cpp"
    # Coverage ramp (global-floor 65->70) — the pure free-text issue-key scan half of
    # ProjectResolver (FindFirstIssueKeyInText) that ProjectComponentResolution.test.cpp
    # does not exercise. ProjectResolver.cpp is already linked above (line ~301).
    Core/ProjectResolverPure.test.cpp
    # Coverage ramp (global-floor 65->70) — pure Plane structured-query project-scoping
    # helper (SetProjectInQuery). Depends only on nlohmann (already linked); no cpr/sqlite.
    Core/PlaneProjectScope.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker/PlaneProjectScope.cpp"
    # keyboard-shortcuts-rebindable PR1 — pure hotkey grammar (Parse/Stringify/
    # FindShortcutConflict; MatchHotkey is ImGui-IO-bound and excluded -> bucket-E)
    # + the rebindable keybinding table (Defaults() parity, JSON round-trip,
    # malformed-skip). ImGuiHotkey.cpp links against the already-linked ImGuiLib;
    # KeybindingsConfig.cpp pulls only nlohmann (already linked).
    Core/ImGuiHotkey.test.cpp
    # ImGui's default shell opener stays compiled out (#2703).
    Core/ImGuiShellOpenDisabled.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui/ImGuiHotkey.cpp"
    Core/KeybindingsConfig.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config/KeybindingsConfig.cpp"
    # bucket-E diagnosability (PR #1432) -- pure, engine-free formatter for the
    # ui_test.run --spawn child-log outcome dump (KO list + pass/fail summary).
    # The ImGui-dependent extraction stays in UiTestScenario.cpp; this rig links
    # only the engine-free UiTestOutcomeFormat.cpp so it pulls no imgui/cpr/sqlite.
    Core/UiTestOutcomeFormat.test.cpp
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Commands/Scenarios/UiTestOutcomeFormat.cpp"
    # Keyboard equivalents for pointer gestures (docs/plans/input-ux-w2-gesture-keys.md) — header-only latch.
    Core/GestureKeysPure.test.cpp
    # The new-issue row's draft as it is sent (Ui/NewIssueDraftPure.h) — header-only.
    Core/NewIssueDraftPure.test.cpp
)

# Whisper dictation router — link the production TU that matches the parent
# SMATCHET_WITH_WHISPER state so the test exe sees the same bindings/stubs
# split as the standalone build. The test file itself compile-switches on
# SMATCHET_WITH_WHISPER (always-compiled — covers both gating states).
if(SMATCHET_WITH_WHISPER)
    target_sources(SmatchetTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Source/Core/src/DictationInsertionRouter_Whisper.cpp")
    target_compile_definitions(SmatchetTests PRIVATE SMATCHET_WITH_WHISPER=1)
else()
    target_sources(SmatchetTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Source/Core/src/DictationInsertionRouter_Stubs.cpp")
    # Explicit =0 so the test TU's value-based `#if SMATCHET_WITH_WHISPER` guard
    # evaluates deterministically (matches the ON path's =1 shape).
    target_compile_definitions(SmatchetTests PRIVATE SMATCHET_WITH_WHISPER=0)
endif()



# Slice 7 of autonomous-debugging-no-creds — header-only NDJSON helper test.
# Gated under SMATCHET_BUILD_AGENT_DEBUG_TESTS (default ON when SMATCHET_BUILD_TESTS).
# Forces SMATCHET_AGENT_DEBUG=1 only on the test TU (the production build's
# OFF/ON state is independent — verified by the test's own `#ifndef` guard).
if(SMATCHET_BUILD_AGENT_DEBUG_TESTS)
    target_sources(SmatchetTests PRIVATE
        Core/SmatchetAgentDebug.test.cpp)
    set_source_files_properties(
        Core/SmatchetAgentDebug.test.cpp
        PROPERTIES COMPILE_DEFINITIONS "SMATCHET_AGENT_DEBUG=1")
    target_include_directories(SmatchetTests PRIVATE
        "${CMAKE_SOURCE_DIR}/tests/_debug")
endif()

target_include_directories(SmatchetTests PRIVATE _helpers)
# tests/monkey — CommandArgSynth.h, shared by the monkey driver + Core/CommandArgSynth.test.cpp.
target_include_directories(SmatchetTests PRIVATE monkey)
target_include_directories(SmatchetTests PRIVATE
    "${CMAKE_SOURCE_DIR}/Source/Plugins/LuaConsole")
# The updater's launch step with a supplied verdict (AppUpdateInternal.h) exists in this program only.
target_compile_definitions(SmatchetTests PRIVATE SMATCHET_UPDATER_TEST_SEAM=1)
target_compile_definitions(SmatchetTests PRIVATE
    "SMATCHET_TESTS_REPO_ROOT=\"${CMAKE_SOURCE_DIR}\"")

# Phase 3 of ai-chat-claude-desktop-parity. `LocalCacheManager`'s AI-chat
# CRUD surface (`AppendChatMessage` / `LoadChatMessages` / ...) is gated on
# `SMATCHET_WITH_AI` in `LocalCacheManager.cpp`. The chat doctest TU
# (`LocalCacheManagerChat.test.cpp`) self-gates with the same guard so the
# rig keeps building when AI is disabled; mirror the parent option here so
# both surfaces toggle together. Matches the `SMATCHET_WITH_WHISPER`
# precedent above.
if(SMATCHET_WITH_AI)
    target_compile_definitions(SmatchetTests PRIVATE SMATCHET_WITH_AI=1)
endif()

# Whisper Phase B — pure helper test surfaces. WhisperApiKeyResolve + WavWriter
# have no third-party deps; WhisperApiClient pulls cpr (already linked) +
# AiErrorRedact (already in CORE sources above) for the multipart Post path.
# Tests cover the pure helpers only — Transcribe() itself is exercised by the
# CLI smoke + future bucket-E scenario, not by ctest (the doctest rig doesn't
# fire live HTTP).
if(SMATCHET_WITH_WHISPER)
    target_sources(SmatchetTests PRIVATE
        Core/WhisperApiKeyResolve.test.cpp
        Core/WhisperApiPayload.test.cpp
        Core/WavWriter.test.cpp
        # Phase C — local backend, downloader catalog, consent gate, mode router.
        Core/ModelCatalog.test.cpp
        # Network-hardening (security audit LOW): host-pin + size-cap policy for the
        # model-download redirect path. Pure decision; no cpr / no I/O.
        Plugins/Whisper/ModelDownloadPolicy.test.cpp
        # Issue #2577: Start decides consent from the passed config (no disk read) + button source guard.
        Plugins/Whisper/ModelDownloaderConsent.test.cpp
        # Preferences page presence cache: stat off the UI thread (debt 2026-11-29) + draw-path source guard.
        Plugins/Whisper/ModelPresenceCache.test.cpp
        Core/WhisperConsentGate.test.cpp
        Core/WhisperHotkeyTapLatch.test.cpp
        Core/WhisperModeRouter.test.cpp
        # Phase E — pure hotkey-descriptor parser.
        Core/HotkeyParse.test.cpp
        Core/HotkeyHookRules.test.cpp
        # The push-to-talk hook thread itself, not the fake. Windows only.
        Plugins/Whisper/GlobalHotkeyRealHook.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper/GlobalHotkey_Win32.cpp"
        # Phase F — silence-trim helper + config-fields round-trip.
        Core/SilenceTrim.test.cpp
        Core/WhisperPrefsFields.test.cpp
        Core/WhisperMockSeams.test.cpp
        Core/WhisperStopCheck.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper/WhisperApiKeyResolve.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper/WhisperApiClient.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper/WavWriter.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper/ModelCatalog.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper/ModelPresenceCache.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper/ModelDownloadPolicy.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper/ModelDownloader.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper/WhisperConsentGate.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper/HotkeyParse.cpp"
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper/SilenceTrim.cpp"
    )
    target_include_directories(SmatchetTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper")
    if(WIN32)
        # ModelDownloader.cpp (compiled into this rig) hashes with BCrypt*.
        target_link_libraries(SmatchetTests PRIVATE bcrypt)
    endif()
    target_compile_definitions(SmatchetTests PRIVATE
        SMATCHET_WHISPER_SRC_DIR="${CMAKE_SOURCE_DIR}/Source/Plugins/Whisper")
endif()

target_include_directories(SmatchetTests PRIVATE
    "${CMAKE_SOURCE_DIR}/Source/Core/include"
    # Subsystem subdirs from source-core-dir-reorg — the test rig compiles
    # moved .cpp directly, so it needs the moved headers' subdirs on the path
    # (bare #includes, no rewrites). Mirrors the main-target fix in CMakeLists.txt.
    "${CMAKE_SOURCE_DIR}/Source/Core/include/Tracker"
    "${CMAKE_SOURCE_DIR}/Source/Core/include/Sync"
    "${CMAKE_SOURCE_DIR}/Source/Core/include/Persistence"
    "${CMAKE_SOURCE_DIR}/Source/Core/include/Config"
    "${CMAKE_SOURCE_DIR}/Source/Core/include/Ui"
    # log-a-bug-github — new Core subsystems (bare #includes in their tests/TUs).
    "${CMAKE_SOURCE_DIR}/Source/Core/include/Diagnostics"
    "${CMAKE_SOURCE_DIR}/Source/Core/include/Privacy"
    "${CMAKE_SOURCE_DIR}/Source/Core/include/Imaging"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Tracker"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Sync"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Persistence"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Config"
    "${CMAKE_SOURCE_DIR}/Source/Core/src/Ui"
    "${CMAKE_SOURCE_DIR}/Source/Core/ThirdParty/ImGuiColorTextEdit"
    # SmatchetImageTextureCache.cpp (the texture-teardown test) includes <stb/stb_image.h>, which lives here;
    # the production targets get this directory from smatchet_configure_core_impl_target.
    "${CMAKE_SOURCE_DIR}/Source/Core/ThirdParty"
    # IconCatalog.test.cpp links SmatchetIconCatalog.cpp, which includes the FA6
    # header + generated catalog (parity with the production SmatchetCoreInterface).
    "${CMAKE_SOURCE_DIR}/Source/Core/ThirdParty/IconsFontAwesome6"
    "${CMAKE_SOURCE_DIR}/Source/Plugins/Mcp"
    "${CMAKE_SOURCE_DIR}/Source/Standalone"
    "${CMAKE_SOURCE_DIR}/tests/support"
    # Generated SmatchetBuildInfo.h (Help > About). This rig does NOT link
    # SmatchetCoreInterface — it re-lists include dirs by hand — so the path the
    # production targets inherit from one INTERFACE line must be repeated here or
    # AboutInfo.cpp silently falls back to its all-"unknown" __has_include branch
    # and AboutInfo.test.cpp's dep-manifest case fails.
    "${SMATCHET_BUILDINFO_DIR}"
)

# Same reason as the include dir above: AboutInfo.cpp reads the build config from
# a $<CONFIG> compile definition (CMAKE_BUILD_TYPE is empty under multi-config
# generators), and this rig doesn't inherit SmatchetCoreInterface's copy.
target_compile_definitions(SmatchetTests PRIVATE
    "SMATCHET_BUILD_CONFIG=\"$<CONFIG>\"")

# SmatchetTheme links ImGuiLib for ImGui::GetStyle() / CreateContext().
# SQLiteCpp is linked at runtime as of Phase 3 — LocalCacheManager.cpp pulls SQLite/Statement
# objects directly (IssueCreatePipeline.cpp is SQLite-free since the ADR-0020 ISyncCache seam —
# it reaches the cache only through the interface). md4c is linked at runtime so MarkdownConvert.cpp
# (transitively used by TrackerFieldPayload) resolves.
target_link_libraries(SmatchetTests PRIVATE
    doctest::doctest
    nlohmann_json::nlohmann_json
    ImGuiLib
    SQLiteCpp
    md4c
    cpr::cpr
    ghc_filesystem
    # Slice 0 WS2 of multi-grid-tabs — JiraCatalogHttpFixture.h serves scripted
    # Jira REST JSON from an in-process loopback server (header-only interface
    # target; same pin the production target links).
    httplib::httplib
)

# ConfigManager.cpp uses CryptProtectData / CryptBinaryToStringA from wincrypt.
# Linked here because the test exe pulls ConfigManager via TrackerFieldValueUtils.
# AttachmentAppUpdateService.cpp uses WinVerifyTrust (installer Authenticode check) from wintrust.
# Win32ClipboardAttachments.cpp PNG-encodes a clipboard bitmap with WIC (windowscodecs, ole32).
if(WIN32)
    # As the product targets have them: a header that includes windows.h must not turn std::min into a macro call here
    # only.
    target_compile_definitions(SmatchetTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(SmatchetTests PRIVATE crypt32 wintrust windowscodecs ole32)
endif()

target_compile_features(SmatchetTests PRIVATE cxx_std_14)
smatchet_apply_test_warnings(SmatchetTests)
# TextEditor.cpp is third-party code that this target compiles itself, so it carries this target's warning flags.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(_smatchet_texteditor_quiet -w)
else()
    set(_smatchet_texteditor_quiet ${SMATCHET_S0_FLAGS})
    list(FILTER _smatchet_texteditor_quiet INCLUDE REGEX "^/w[e1][0-9]+$")
    list(TRANSFORM _smatchet_texteditor_quiet REPLACE "^/w[e1]" "/wd")
endif()
set_source_files_properties("${CMAKE_SOURCE_DIR}/Source/Core/ThirdParty/ImGuiColorTextEdit/TextEditor.cpp"
    PROPERTIES COMPILE_OPTIONS "${_smatchet_texteditor_quiet}")

# B8 (/EHsc on SmatchetTests, docs/plans/b8-bucket-e-coverage.md) — force
# C++ exception unwinding ON for the doctest rig, immune to flag clobbering. The
# default /EHsc normally arrives via CMAKE_CXX_FLAGS, but two things can strip it
# for the test build: (1) a partial/stale configure that leaves CMAKE_CXX_FLAGS
# empty (observed locally: the app build dir had `/DWIN32 /D_WINDOWS /EHsc`, the
# test build dir had an EMPTY CMAKE_CXX_FLAGS), and (2) cpr 1.9.2 appending
# `-Wall -Wextra -Wpedantic -Werror` to CMAKE_CXX_FLAGS mid-configure (CMakeLists.txt
# ~L488), which turns the resulting C4530 "unwind semantics not enabled" into a fatal.
# Without /EHsc, doctest's CHECK_THROWS* static_asserts fire C2338. PRIVATE + the
# MSVC generator-expression guard keep Clang/Linux test presets untouched.
target_compile_options(SmatchetTests PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/EHsc>)

# cl.exe stops at 65,279 sections per object file (C1128). Core/OfflineQueueServiceRuntime.test.cpp got there once in
# the Release build for ARM64, which runs after a merge only, and other test files are not far behind. For the whole
# target, so that no list of large files needs care. scripts/dev/check-warning-flags.py fails a pull request without it.
target_compile_options(SmatchetTests PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)

# Pillar-3 sanitizer coverage of the doctest rig (infra: asan-doctest-rig-not-instrumented).
# The ninja-msvc-asan preset historically instrumented only the app targets
# (SmatchetStandalone / SmatchetCore_DX12), so heap UAF inside a test TU compiled
# UNINSTRUMENTED and could never trip ASan — every prior "ASan-clean" doctest claim
# was vacuous. SMATCHET_SANITIZE_TESTS opts the doctest rig into ASan; the
# ninja-msvc-asan preset now sets it ON by default (with SMATCHET_BUILD_TESTS=ON),
# so the WS-A cancel repro (Core/UserInfoActivityCancelUaf.test.cpp) and the whole
# rig run GENUINELY instrumented. The historical /RTC1-vs-/fsanitize=address SIGABRT
# (exception-based death tests, e.g. SmatchetResult.test.cpp CHECK_THROWS_AS) is
# resolved upstream: smatchet_strip_msvc_rtc_for_asan() (cmake/Sanitizers.cmake,
# called from the root before any target) strips /RTC* tree-wide under MSVC ASan,
# so the throw/unwind path no longer aborts. The knob stays a knob (default OFF
# globally) so non-asan test presets are unaffected; the asan preset flips it on.
# ImGuiLib stays uninstrumented (linked as-is); MSVC ASan tolerates the mixed link.
# Manual run THROUGH the MSVC env (the clang_rt.asan_dynamic DLL must be on PATH):
#   with-msvc-env.sh bash -c 'ASAN_OPTIONS=abort_on_error=1 ./...SmatchetTests.exe'
option(SMATCHET_SANITIZE_TESTS "Apply SMATCHET_SANITIZER to the SmatchetTests and SmatchetLuaTests doctest rigs" OFF)
if(SMATCHET_SANITIZE_TESTS)
    smatchet_apply_sanitizers(SmatchetTests)
endif()

# Static-link the C++ + GCC runtime so ctest can run SmatchetTests.exe from any
# directory (PATH-independent). Mirrors what SMATCHET_WINDOWS_FULLY_STATIC_RUNTIME
# does for SmatchetStandalone in the publish preset.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(SmatchetTests PRIVATE
        -static-libgcc
        -static-libstdc++
        -static
    )
endif()

# Helper executables for SubprocessCapture.test.cpp + ChildProcessSpawn.test.cpp. These are tiny
# stdlib-only binaries the doctest spawns to exercise exit codes, timeouts,
# cancel tokens, and stdout caps without depending on platform shell
# builtins. The resolved binary directory is threaded into SmatchetTests as
# a compile-time string so the test discovers the helpers without env vars.
add_executable(subproc_helper_exit _helpers/subproc_helper_exit.cpp)
add_executable(subproc_helper_sleep _helpers/subproc_helper_sleep.cpp)
add_executable(subproc_helper_flood _helpers/subproc_helper_flood.cpp)
add_executable(subproc_helper_env _helpers/subproc_helper_env.cpp)
target_compile_features(subproc_helper_exit PRIVATE cxx_std_14)
target_compile_features(subproc_helper_sleep PRIVATE cxx_std_14)
target_compile_features(subproc_helper_flood PRIVATE cxx_std_14)
target_compile_features(subproc_helper_env PRIVATE cxx_std_14)
foreach(_helper subproc_helper_exit subproc_helper_sleep subproc_helper_flood subproc_helper_env)
    smatchet_apply_test_warnings(${_helper})
endforeach()
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(subproc_helper_exit PRIVATE -static-libgcc -static-libstdc++ -static)
    target_link_options(subproc_helper_sleep PRIVATE -static-libgcc -static-libstdc++ -static)
    target_link_options(subproc_helper_flood PRIVATE -static-libgcc -static-libstdc++ -static)
    target_link_options(subproc_helper_env PRIVATE -static-libgcc -static-libstdc++ -static)
endif()
add_dependencies(SmatchetTests subproc_helper_exit subproc_helper_sleep subproc_helper_flood subproc_helper_env)
target_compile_definitions(SmatchetTests PRIVATE
    "SMATCHET_TEST_HELPER_DIR=\"$<TARGET_FILE_DIR:subproc_helper_exit>\"")



add_test(NAME smatchet_tests COMMAND SmatchetTests)

# Glob-vs-list guard (build-quality-velocity-hardening #5 + close-gate-gaps Slice 5):
# the SmatchetTests source list above is hand-maintained — a new *.test.cpp that is
# never added is silently uncompiled, so its assertions never run yet CI stays green
# (false green). Assert at configure time that every test on disk under Core/ AND
# Plugins/ is referenced somewhere in THIS file. Text-match the full tests/-relative
# path (not the SOURCES property) so conditionally-gated tests (the Whisper /
# agent-debug blocks) still count. Slice 5 widened the Core-only original to Plugins/
# (Mcp + LuaConsole carry the same false-green risk). Mirrored by
# agents/scripts/core/check-test-list.sh (--check/--selftest).
file(GLOB _smatchet_unit_test_files RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
     "${CMAKE_CURRENT_SOURCE_DIR}/Core/*.test.cpp"
     "${CMAKE_CURRENT_SOURCE_DIR}/Plugins/*/*.test.cpp")
file(READ "${CMAKE_CURRENT_LIST_FILE}" _smatchet_tests_cml_text)
set(_smatchet_unlisted_tests "")
foreach(_tf IN LISTS _smatchet_unit_test_files)
    string(FIND "${_smatchet_tests_cml_text}" "${_tf}" _tf_pos)
    if(_tf_pos EQUAL -1)
        list(APPEND _smatchet_unlisted_tests "${_tf}")
    endif()
endforeach()
if(_smatchet_unlisted_tests)
    string(REPLACE ";" "\n  " _smatchet_unlisted_pretty "${_smatchet_unlisted_tests}")
    message(FATAL_ERROR
        "tests/CMakeLists.txt: these tests/{Core,Plugins}/**/*.test.cpp exist on disk but are "
        "referenced nowhere in this file — they would be silently uncompiled (false green):\n  "
        "${_smatchet_unlisted_pretty}\n"
        "Add each to add_executable(SmatchetTests ...) (or the appropriate conditional block).")
endif()

# Sync-cache purity guard (ADR-0020 / ilocalcache-seam PR2): the service-test TUs + the shared
# deps fakes must stay SQLite-free at the CONSTRUCTION + DIRECT-INCLUDE level — they run on
# FakeSyncCache (contract-suite-verified). Transitive `<SQLiteCpp/...>` via the service headers'
# AppController.h include is the known, accepted residual (ADR-0020; debt.md tracks closing it).
# SQLite-by-design TUs (the contract suite's real half, the RealCacheSmoke backstop, the LCM
# impl/migration TUs) are deliberately NOT in this set. NOTE: the regex sees comments too —
# don't spell the construct `LocalCacheManager(` in a comment inside the set (reword instead;
# keeps the guard a simple, dependable text match).
set(_smatchet_pure_sync_test_files
    Core/BackendSwitchRace1081.test.cpp
    Core/OfflineQueueServiceRuntime.test.cpp
    Core/OfflineQueueRowActions.test.cpp
    Core/PendingActionQueueService.test.cpp
    Core/QueuedRowDiscards.test.cpp
    Core/ReplayReachability.test.cpp
    Core/ReplaySchedule.test.cpp
    Core/OfflineQueueTwoBackendReplay.test.cpp
    Core/OfflineQueueBackendSwap.test.cpp
    Core/OfflineQueueBackendKey.test.cpp
    Core/TicketSyncService.test.cpp
    Core/TrackerBackendFactoryConfig.test.cpp
    Core/IssueCreatePipelineIntegration.test.cpp
    # EditMetaCacheService (AppController god-object decomposition Phase 1) — the service-test
    # TUs + FakeEditMetaDeps stay SQLite-free (run on header-only fakes; the editmeta cache is
    # plain in-memory containers, no LocalCacheManager).
    Core/EditMetaCacheService.test.cpp
    Core/EditMetaScopePure.test.cpp
    Core/EditMetaCacheConcurrent.test.cpp
    # FieldEditPipelineService (Phase 2) + its fake stay SQLite-free too (HasCache() is a
    # predicate, not the raw Cache* — ADR-0020 sync-cache purity).
    Core/FieldEditPipelineService.test.cpp
    Core/FieldEditBulkCommit.test.cpp
    # ConnectivityMonitorService (Phase 3) + its fake stay SQLite-free — the FSM is plain in-memory
    # state + a std::async probe future; no LocalCacheManager. Replay-timer pushes route through the
    # deps interface (recorded in the fake), never a Cache*.
    Core/ConnectivityMonitorService.test.cpp
    # IssueTransitionsCacheService (Pillar 6 status combo), ProjectComponentsCacheService (S11) and the
    # project-list lookup (S12) reach their lookup store through ILookupCache/FakeLookupCache only.
    Core/IssueTransitionsCacheService.test.cpp
    Core/ProjectComponentsCacheService.test.cpp
    Core/LabelListCacheService.test.cpp
    Core/ProjectListLookup.test.cpp
    Core/KnownJiraProjects.test.cpp
    support/FakeEditMetaDeps.h
    support/FakeLookupCache.h
    support/FakeFieldEditDeps.h
    support/FakeConnectivityDeps.h
    support/FakeOfflineQueueDeps.h
    support/FakeTicketSyncDeps.h
    support/FakeSyncCache.h)
foreach(_pf IN LISTS _smatchet_pure_sync_test_files)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/${_pf}" _pf_text)
    # Re-configure when a guarded file changes — file(READ) alone registers no dependency, so a
    # violation introduced after the last configure would pass local incremental builds.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${_pf}")
    # [>({] covers the construction forms actually in use: make_unique<LocalCacheManager>(...),
    # unnamed brace-init LocalCacheManager{...}, and temporaries LocalCacheManager(...). A NAMED
    # stack variable (`LocalCacheManager mgr(...)`) is not cheaply text-matchable — the
    # direct-include rule below is the backstop for that form. (Review HIGH: the original
    # `[ \t]*\(` pattern matched NONE of the real construction forms — vacuous.)
    if(_pf_text MATCHES "LocalCacheManager[ \t]*[>({]")
        message(FATAL_ERROR
            "tests/${_pf}: constructs LocalCacheManager — this TU is in the SQLite-free service-test "
            "set (ADR-0020 sync-cache purity). Use FakeSyncCache, or move the case to an impl TU "
            "(LocalCacheManager*.test.cpp / LocalCacheTicketsV2Migration.test.cpp).")
    endif()
    if(_pf_text MATCHES "#include[ \t]*\"[^\"]*(LocalCacheManager|SqliteMemFixture)\\.h\"")
        message(FATAL_ERROR
            "tests/${_pf}: direct-includes LocalCacheManager.h/SqliteMemFixture.h — this TU is in "
            "the SQLite-free service-test set (ADR-0020 sync-cache purity). Reach the cache through "
            "ISyncCache/FakeSyncCache.h instead.")
    endif()
endforeach()

# ---------------------------------------------------------------------------
# Issue #1068 Android OpenSSL fail-fast — behavioral configure-probe (WS5 item 19,
# docs/plans/mobile-mvp-completion.md). Drives the REAL per-ABI static-OpenSSL
# resolve block (cmake/SmatchetThirdParty.cmake smatchet_prepare_cpr) in `cmake -P`
# script mode against committed fixture trees under fixtures/android-openssl/ — no
# NDK, compiler, or cpr fetch needed. These are pure-CMake tests (no SmatchetTests
# link dep) so they run even when the C++ suite is gated off, and the Windows
# test/Coverage CI job exercises them via ctest.
#
# Division of labour: the static text gate (agents/scripts/project/test-mobile-security.sh,
# CI "Android security gate") proves the marker sentence is bound to a
# message(FATAL_ERROR); THIS probe proves the EXISTS-triple guard LOGIC actually
# fails the configure (catches an AND->OR / wrong-filename regression that keeps the
# text). tests/bats/android_openssl_failfast.bats mirrors these cases locally and
# adds whitespace-normalized marker-text assertions (cmake wraps FATAL_ERROR text, so
# ctest gates on the deterministic EXIT CODE here, not a wrap-fragile output regex).
set(_ossl_probe "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android-openssl/probe.cmake")
set(_ossl_thirdparty "${CMAKE_SOURCE_DIR}/cmake/SmatchetThirdParty.cmake")
set(_ossl_fix "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/android-openssl")

# Complete per-ABI tree (libssl.a + libcrypto.a + opensslv.h) resolves: exit 0 + PROBE_OK.
add_test(NAME android_openssl_failfast_complete
    COMMAND "${CMAKE_COMMAND}"
        "-DSMATCHET_THIRDPARTY_CMAKE=${_ossl_thirdparty}"
        "-DSMATCHET_ANDROID_OPENSSL_BASE=${_ossl_fix}/complete"
        -DANDROID_ABI=arm64-v8a -P "${_ossl_probe}")
set_tests_properties(android_openssl_failfast_complete PROPERTIES
    PASS_REGULAR_EXPRESSION "PROBE_OK")

# Missing libcrypto.a -> the EXISTS-triple guard fails the configure (nonzero exit).
add_test(NAME android_openssl_failfast_missing_crypto
    COMMAND "${CMAKE_COMMAND}"
        "-DSMATCHET_THIRDPARTY_CMAKE=${_ossl_thirdparty}"
        "-DSMATCHET_ANDROID_OPENSSL_BASE=${_ossl_fix}/missing-crypto"
        -DANDROID_ABI=arm64-v8a -P "${_ossl_probe}")
# Validate the SPECIFIC #1068 fail-fast, not just a nonzero exit: PASS only when the
# OpenSSL-pinning FATAL_ERROR text appears (whitespace-tolerant — CMake word-wraps the
# message), and FAIL hard if the PROBE_OK success marker ever shows. PASS_REGULAR_EXPRESSION
# ignores the exit code, so it supersedes (and must replace, not pair with) WILL_FAIL.
set_tests_properties(android_openssl_failfast_missing_crypto PROPERTIES
    PASS_REGULAR_EXPRESSION "Android[ \t\r\n]+requires[ \t\r\n]+a[ \t\r\n]+pinned[ \t\r\n]+static[ \t\r\n]+OpenSSL"
    FAIL_REGULAR_EXPRESSION "PROBE_OK")

# Missing public headers -> fail the configure (nonzero exit).
add_test(NAME android_openssl_failfast_missing_header
    COMMAND "${CMAKE_COMMAND}"
        "-DSMATCHET_THIRDPARTY_CMAKE=${_ossl_thirdparty}"
        "-DSMATCHET_ANDROID_OPENSSL_BASE=${_ossl_fix}/missing-header"
        -DANDROID_ABI=arm64-v8a -P "${_ossl_probe}")
set_tests_properties(android_openssl_failfast_missing_header PROPERTIES
    PASS_REGULAR_EXPRESSION "Android[ \t\r\n]+requires[ \t\r\n]+a[ \t\r\n]+pinned[ \t\r\n]+static[ \t\r\n]+OpenSSL"
    FAIL_REGULAR_EXPRESSION "PROBE_OK")

# Complete base but an unbuilt ABI (Gradle drives both ABIs from one base) -> fail.
add_test(NAME android_openssl_failfast_missing_abi
    COMMAND "${CMAKE_COMMAND}"
        "-DSMATCHET_THIRDPARTY_CMAKE=${_ossl_thirdparty}"
        "-DSMATCHET_ANDROID_OPENSSL_BASE=${_ossl_fix}/complete"
        -DANDROID_ABI=mips -P "${_ossl_probe}")
set_tests_properties(android_openssl_failfast_missing_abi PROPERTIES
    PASS_REGULAR_EXPRESSION "Android[ \t\r\n]+requires[ \t\r\n]+a[ \t\r\n]+pinned[ \t\r\n]+static[ \t\r\n]+OpenSSL"
    FAIL_REGULAR_EXPRESSION "PROBE_OK")

# No base supplied -> block is skipped (not fatal): exit 0 + PROBE_OK. The probe
# falls back to ENV{SMATCHET_ANDROID_OPENSSL_BASE} when the CMake var is unset and CI
# exports that var for the real Android build, so pin it empty for a true no-base case.
add_test(NAME android_openssl_failfast_no_base
    COMMAND "${CMAKE_COMMAND}"
        "-DSMATCHET_THIRDPARTY_CMAKE=${_ossl_thirdparty}"
        -DANDROID_ABI=arm64-v8a -P "${_ossl_probe}")
set_tests_properties(android_openssl_failfast_no_base PROPERTIES
    PASS_REGULAR_EXPRESSION "PROBE_OK"
    ENVIRONMENT "SMATCHET_ANDROID_OPENSSL_BASE=")

# ============================================================================
# Tier-3 Commands invocation harness (commands-invocation-harness.md Slice 1).
#
# The 24 Builtin/BuiltinCommands_*.cpp TUs register against the AppController
# god-object, so they can never join SmatchetTests (which compiles core TUs
# directly — linking the full-core archive there would duplicate symbols).
# This SEPARATE doctest target links the existing SmatchetCore_PosixCheck
# STATIC archive (the whole CORE_SOURCES set minus the GL-host TU) plus the
# same third-party set the app links, constructs a real headless AppController
# (its ctor is an Impl back-reference + one GridLiveContext — no GL, no I/O),
# registers ALL builtins, and drives CommandRegistry::Dispatch through the
# pre-handler pipeline. Linux-only by construction (the archive exists only
# under SMATCHET_BUILD_POSIX_CORE_CHECK=ON); the mobile-posix-core-check CI
# lane builds + runs it with -DSMATCHET_BUILD_TESTS=ON.
# ============================================================================
if(UNIX AND SMATCHET_BUILD_POSIX_CORE_CHECK)
    add_executable(SmatchetCommandsTests
        Commands/BuiltinCommandsDispatch.test.cpp
        # Mutated requests through the MCP server's real routes, in memory. It includes McpPlugin.cpp itself under
        # another class name, so only the plugin's pure half is a source here.
        Plugins/Mcp/McpRequestFuzz.posix.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Mcp/McpJsonRpcPure.cpp"
        # ticket.create from the palette runs the create / offline queue on a worker and toasts the outcome (#2580).
        Commands/TicketCreateOffUiThread.posix.test.cpp
        # config.set through the real AppController poster into the UI session (#2770), and the completion post.
        Commands/ConfigSetLiveUi.posix.test.cpp
        # The credential fields of Preferences in the real UI session: settings to fields and back, and the wipe.
        Commands/TrackerCredentialDraft.posix.test.cpp
        # The screenshot scenarios' pinned config fields: held through the capture, never saved, then released.
        Commands/ScenarioPinnedConfig.posix.test.cpp
        # draft.save / draft.list through the registry into the running draft store and its file.
        Commands/DraftCommands.posix.test.cpp
        # Links and attachments handed to a stand-in xdg-open: argument, launch failure, reaping (#2702, #2703).
        Core/ExternalOpen.posix.test.cpp
        Core/AppControllerFieldCatalog.posix.test.cpp
        # The assignee and priority cells of a Plane profile upgraded from 0.7.0, before its field list is fetched (#3608).
        Core/AppControllerPlaneUpgrade.posix.test.cpp
        # A refresh whose option lists partly failed fills them from the saved copy and keeps that copy (#2933).
        Core/AppControllerIncompleteCatalog.posix.test.cpp
        # A refresh started for a worker fills the pane it was started in, not the one focused when it runs.
        Core/AppControllerCatalogRefreshPane.posix.test.cpp
        # A settings file that cannot be read at startup: saved recent picks survive, and the toast text (#2646).
        Core/AppControllerUnreadableConfig.posix.test.cpp
        # The project picker's listing while the pane switches tracker: the old backend outlives the request.
        Core/ProjectPickerLiveSwap.posix.test.cpp
        # The merge-watch notify server: one per port, and it gives the port back when it stops.
        Core/MergeWatchNotifyServer.posix.test.cpp
        # The same file runs in SmatchetTests: this is the binary that runs on Linux (#2898).
        Core/LayoutFileUnreadable.test.cpp
        # The same through the UI session: EnsurePanesLoaded and PersistPanes (#2898).
        Core/PaneLayoutSession.posix.test.cpp
        # A Jira site switch re-arms every pane still on the previous Jira site to sync on the new one (#2446).
        Core/AppControllerJiraSiteSwitch.posix.test.cpp
        # A Linear pane's first sync with a key nobody identified: one question, cached rows kept offline.
        Core/AppControllerLinearAccount.posix.test.cpp
        # The same file runs in SmatchetTests: this is the binary that runs on Linux.
        Core/JiraClientSiteBinding.test.cpp
        # The same file runs in SmatchetTests: the updater's update check and download guards (release gate R8).
        Core/AppUpdateCheck.test.cpp
        Core/AppUpdateListing.test.cpp
        # The mention popup's people search never reaches, or credits its answer to, another site than the latched one.
        Core/AppControllerPaneBoundSearch.posix.test.cpp
        # An activity scan ended by its closing window is neither logged as a failure nor counted as a live answer.
        Core/AppControllerUserActivityCancel.posix.test.cpp
        # Annotate's assign keeps the people already assigned where a tracker writes the whole list.
        Core/AppControllerAssignPerson.posix.test.cpp
        # File-backed by design (named in .coderabbit.yaml's test rules): the cache recreate deletes and reopens
        # the database file, so this TU opens a real file inside the test env's temp directory.
        Core/AppControllerCacheRecreate.posix.test.cpp
        # The startup cache open on a worker: Opening gate, session-only degrade, retry, abort on destruction.
        Core/AppControllerStartupCacheOpen.posix.test.cpp
        # The cold-start timeline marks from the launch cache open, and the registered cold-start scenario's rows.
        Core/ColdStartTimeline.posix.test.cpp
        # ~AppController joins tasks launched while shutdown begins (#2308): a stress over the real controller.
        Core/AppControllerShutdown.posix.test.cpp
        # ticket.set_field_bulk at quit: BeginClosing queues an MCP call's unsent rows (#2698), and a palette job whose
        # task the quit destroyed unrun has its rows queued after the worker join (#2700).
        Core/AppControllerBulkEditShutdown.posix.test.cpp
        # A pane's roster read (owned ids only) and the in-memory apply of a saved row (cache-hardening RP-2),
        # and the group members a pane keeps.
        Core/AppControllerPaneRoster.posix.test.cpp
        # What a call reads or changes with several panes open: catalog project, user roster, cancel, value names.
        Core/AppControllerPaneScope.posix.test.cpp
        # A created or prefetched issue joins the pane it was made for; whose options resolve a queued row.
        Core/AppControllerSavedIssueInPane.posix.test.cpp
        # Which queued writes are sent while panes on two trackers are open (#3303).
        Core/AppControllerReplayTrackers.posix.test.cpp
        # The daily namespace retention sweep as the controller runs it: due, owned file only, queue-safe (RP-5).
        Core/AppControllerCacheRetention.posix.test.cpp
        # What becomes of a cached issue the pane's query no longer returns (#3169).
        Core/AppControllerCacheRowRetention.posix.test.cpp
        # Each pane's owned id set saved and restored across a restart, and the stale-delete hold (RP-4).
        Core/AppControllerPaneOwnedPersist.posix.test.cpp
        # Bare issue keys: which configured Jira site has which project, over the real local cache (work item 02).
        Core/KnownJiraProjectsLocalCache.posix.test.cpp
        # The cache Trace log: the startup open and the pane-owned restore write their Trace lines, none at Info.
        Core/CacheTraceLogging.posix.test.cpp
        # The production field-icon fetch over a real cpr GET against a loopback server: the streaming body cap
        # stops an oversized transfer, and no redirect is followed (the attack-surface icon-fetch entry).
        Core/SmatchetFieldIconFetch.posix.test.cpp
        # The field-icon resolve orchestration through the grid entry point with the fetch, clock and launcher
        # seams: a dropped or throwing launch releases its in-flight key, and the backoff expires on a fake clock.
        Core/SmatchetFieldIconResolve.posix.test.cpp
        Core/FieldIconPathConfine.test.cpp
        # The issue of a direct bug report over loopback: its own server and token create it (#3451).
        Core/BugReportIssue.posix.test.cpp
        # Sending a report over loopback: every way it can fail, and what is removed again after a refusal.
        Core/ReportSender.posix.test.cpp
        # The report dialog in a headless ImGui context: sent equals shown, one send, no stuck state, one crash report.
        Core/BugReportDialog.posix.test.cpp
        # The attachment download over real redirects: which server receives the tracker credentials.
        Core/TrackerDownloadRedirect.posix.test.cpp
        # The controller's edit-meta prune also bounds the live transitions map (#2537): the call site itself.
        Core/AppControllerTransitionsPrune.posix.test.cpp
        # The MCP server's stop, restart, port and instance.json over real loopback HTTP (#3031, #3053, #3055, #3056).
        # The plugin's own sources: SMATCHET_WITH_MCP is off in this lane, which only drops their activity-panel calls.
        Plugins/Mcp/McpPluginLifecycle.posix.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Mcp/McpPlugin.cpp"
        # Frozen contract surfaces (release gate R6): the snapshot helper's own cases, then one TU per surface.
        # Each compares what the running code exposes with a checked-in file under tests/contracts/.
        Commands/ContractSnapshotHelper.posix.test.cpp
        Commands/CommandContractSnapshot.posix.test.cpp
        Commands/ConfigContractSnapshot.posix.test.cpp
        Commands/TrackerRequestContractSnapshot.posix.test.cpp
        # The MCP tools/list builder. This preset builds without MCP, so the plugin's pure TU is compiled here.
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Mcp/McpJsonRpcPure.cpp"
        # The real Annotate window in a headless ImGui context: no UI-thread wait on a loading file (#3194), a stale
        # day lookup is dropped (#3200), Esc closes only the dialog (#3201).
        Core/AnnotateAnalysisUi.posix.test.cpp
        # User Info: a load a close cut short is loaded again (#3278); groups come from the pane's tracker (#3280).
        Core/UserInfoWindow.posix.test.cpp
        # Plan Docs: only the blocks in view are drawn (#3261); opening the shown document reads it again (#3263).
        Core/PlanDocViewer.posix.test.cpp
        # History: "none" only when the tracker answered (#3225).
        Core/HistoryViewer.posix.test.cpp
        # The answer of fields.list_available for a Jira default pane in the catalog orders that lost the synthetic
        # History and Comments fields in 0.6.9 and 0.7.0 (#3482).
        Core/FieldsListAvailableCatalogOrder.posix.test.cpp
    )
    # Where the contract snapshot tests find tests/contracts/ and the role-interface headers they scan.
    target_compile_definitions(SmatchetCommandsTests PRIVATE
        "SMATCHET_TESTS_REPO_ROOT=\"${CMAKE_SOURCE_DIR}\"")
    target_include_directories(SmatchetCommandsTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Source/Plugins/Mcp" # McpJsonRpcPure.h
        "${CMAKE_SOURCE_DIR}/Source/Core/include"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Tracker"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Sync"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Persistence"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Config"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Ui"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Diagnostics"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Privacy"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Imaging"
    )
    # Link order: the archive first, then the third parties its objects reference.
    # SmatchetTextEdit is the OBJECT lib carrying ImGuiColorTextEdit's TextEditor
    # (deliberately outside CORE_SOURCES — see the root CMakeLists per-world note).
    target_link_libraries(SmatchetCommandsTests PRIVATE
        doctest::doctest
        nlohmann_json::nlohmann_json
        SmatchetCore_PosixCheck
        SmatchetTextEdit
        ImGuiLib
        md4c
        cpr::cpr
        SQLiteCpp
        ghc_filesystem
        httplib::httplib
    )
    # Keep this exe coherent with the (possibly sanitized) core archive: no-op unless
    # SMATCHET_SANITIZER is set, but if the build dir IS configured for ASan (the monkey
    # nightly does), the exe must link the runtime too or it fails at link time.
    smatchet_apply_sanitizers(SmatchetCommandsTests)
    smatchet_apply_test_warnings(SmatchetCommandsTests)
    add_test(NAME smatchet_commands_tests COMMAND SmatchetCommandsTests)

    # ============================================================================
    # Nightly command-registry MONKEY (docs/plans/nightly-monkey-tester.md).
    # Same headless archive + link recipe as SmatchetCommandsTests, but a standalone
    # int main() (no doctest) so it takes --seed/--steps for reproducible replay. It
    # fires a long SEEDED sequence of randomized-but-guaranteed-pre-handler-reject
    # dispatches at CommandRegistry::Dispatch (see tests/monkey/), catching crashes /
    # UB / contract breaks the scripted tests never reach. Linux-only by construction.
    # ============================================================================
    # Layer 1b (handler mode) links the fake Jira backend fixture so the driver can boot a
    # fully-initialized AppController with no network. JiraFakeTrackerFixture.cpp is the only
    # tests/support .cpp needed (ScriptedTrackerBackendFactory.h / FakeTrackerClient.h are
    # header-only; the Jira mapper it calls is already in SmatchetCore_PosixCheck).
    add_executable(SmatchetMonkeyCli
        monkey/monkey_command_registry.cpp
        support/JiraFakeTrackerFixture.cpp)
    target_include_directories(SmatchetMonkeyCli PRIVATE
        "${CMAKE_SOURCE_DIR}/Source/Core/include"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Tracker"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Sync"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Persistence"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Config"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Ui"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Diagnostics"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Privacy"
        "${CMAKE_SOURCE_DIR}/Source/Core/include/Imaging"
        "${CMAKE_CURRENT_SOURCE_DIR}/monkey"   # CommandArgSynth.h
        "${CMAKE_CURRENT_SOURCE_DIR}/support"  # JiraFakeTrackerFixture.h / ScriptedTrackerBackendFactory.h
    )
    target_link_libraries(SmatchetMonkeyCli PRIVATE
        nlohmann_json::nlohmann_json
        SmatchetCore_PosixCheck
        SmatchetTextEdit
        ImGuiLib
        md4c
        cpr::cpr
        SQLiteCpp
        ghc_filesystem
        httplib::httplib
    )
    smatchet_apply_sanitizers(SmatchetMonkeyCli)
    smatchet_apply_test_warnings(SmatchetMonkeyCli)
    # Bounded, fixed-seed smoke so the driver never bit-rots and stays reproducible. The
    # nightly runs the binary directly with a large --steps/--time-budget-ms budget.
    add_test(NAME monkey_command_registry_smoke
             COMMAND SmatchetMonkeyCli --mode=prehandler --seed=1 --steps=500)
    # Layer 1b handler-mode smoke — absolute fixture path so it resolves under ctest's build
    # working dir. Boots a fully-initialized headless AppController vs the fake Jira backend.
    add_test(NAME monkey_command_handlers_smoke
             COMMAND SmatchetMonkeyCli --mode=handlers --seed=1 --steps=300
                     --fixture=${CMAKE_SOURCE_DIR}/tests/fixtures/jira_backend/basic-grid.json)
endif()
