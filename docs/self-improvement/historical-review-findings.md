# Historical code-review findings

> Findings from sweeping **already-merged** PRs with the
> `historical-code-review` skill (`agents/_shared/skills/historical-code-review/`)
> + `agents/scripts/core/historical-review-survivors.sh`. Each PR is
> reviewed for **only the lines it introduced that are still alive and untouched
> at `origin/develop`** — code a newer PR already changed/fixed is excluded by
> construction, so nothing here is already-resolved.
>
> Reviewer model: `code-review` (opus/high). Findings are advisory backlog, not
> auto-fixed. User-visible product defects should be elevated to GitHub Issues
> (ADR-0014); the rest is tech-debt. Newest batch on top.

## Batch 37 — Pass B part 4: commands, dictation, AI assistant and core files (41 chunks, 2026-12-24) — 2 fixed elsewhere, 180 open

**This is a second look, not a new range. The frontier line in Batch 33 stays as it is.** Pass B reviews the surviving lines of every PR up to #2676 that CodeRabbit did not review, or reviewed only in part, ordered by risk.

Coverage: **26,356 surviving lines from 289 PRs in 41 chunks; 41 returned, 0 missing.** A PR can have more lines in later parts, so no PR is declared clean here. Net: **5 CRITICAL, 12 HIGH, 74 MEDIUM, 91 LOW** (182 findings, 158 `userVisible`). 83 Issues cover the defects at MEDIUM and above that are not already tracked.

**Method.** As in Batch 33, at the same baseline (develop `bd670e901`). From this part on each chunk gets one independent review by a top model at high effort that covers correctness, runtime and safety together, instead of two, to keep usage within the limits. Every finding then got an adversarial check, and each CRITICAL and HIGH two skeptics. None was refuted by the skeptics. The code behind each CRITICAL and HIGH that was not already an Issue was read again before filing. Nothing was run in the app; small test programs were used where a finding says so. Findings were also compared with develop at `545306720`. Five MEDIUM findings are about test scenarios that check less than they claim; they stay in this ledger and have no Issue.

**Headlines.** With a local or DeepSeek model selected, a rejected or empty address makes the assistant send the prompt and ticket text to OpenAI (#3082). Dictation in "Local only" mode uploads the recording when the model is not installed (fix in open PR #2925). Adding a label in bulk removes the labels a ticket already has when the view does not show them (#3083). The next-view and previous-view keys load the issues of the previous view (#3084), and "Save as new" overwrites the saved query of the original view (#3085). Due dates are one day early west of UTC (#3087). The assistant sends only the last message to the model (#3088).

**Already known, confirmed again and not counted:** LOW findings that earlier batches or debt entries already hold; Lua global actions missing at start (#3047); MCP activity text cut inside a letter (#3058); a Lua cell button that refreshes its own cell crashes the app (#3034); a client built later does not get the shutdown signal (debt entry `2026-12-22-write-target-latch-and-rebuilt-client-gaps.md`); a created issue is missing from the grid (#2982); a pane hidden for 30 seconds is empty when shown again (#2980); a pane title with an invalid character closes the app (#3074); an MCP client can approve a Lua script by itself (fix in open PRs #3027 and #2925); catalog texts and lists read without the lock (#2988); connection texts read from another thread (#2991); dictation in "Local only" mode uploads the recording when the model is missing (fix in open PR #2925); group members of the previous site are shown (#2990); rows fetched for bulk import never reach the pane (#2983); switching views saves an unconfirmed query (#2918); the ticket commands wait for the tracker on the UI thread (#2826).

### Actionable set — CRITICAL, HIGH and MEDIUM (91)

Shortened. The full text of all 182 is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl) (`batch: batch-37`).

**CRITICAL (5)**

- **F1 · #2565 (13bee612) · `Source/Core/src/AppController_PaneContexts.cpp:339`** · **userVisible** — EnsurePaneContextLive runs in the grid's ImGui draw path and calls ConfigManager::Load() when it creates a pane context, while holding gridContextsMutex_. The config cache is invalidated by every config save, so the call can read and parse the config files and load the secrets on the UI thread. **Fix:** Pass the caller's in-memory TrackerConfig (d.cfg, already at the call site) into EnsurePaneContextLive and resolve the site key from it before taking gridContextsMutex_. *open (Issue #3094)*
- **F2 · #2672 (d2de19d5) · `Source/Core/src/Commands/Builtin/BuiltinCommands_Perf.cpp:217`** · **userVisible** — perf.toggle_panel writes the settings file synchronously on whatever thread dispatched it. The comment at lines 206-210 says the write is off the UI thread, but a palette dispatch runs on the UI thread: CommandPaletteUi::Draw -> drainPendingDispatch -> CommandRegistry::Dispatch -> this handler. **Fix:** When the caller is on the UI thread, do not call UpdateConfigJson: flip g_ui.showPerformance and let PersistWindowOpenPreferences / config_save::EnqueueTrackerConfig save it, as … *open (Issue #3096)*
- **F3 · #2432 (60e4ea0e) · `Source/Core/src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp:362`** · **userVisible** — ticket.set_field_bulk add / remove treats a field that was never fetched as an empty field. row.From comes from CachedTicket::GetFieldValue, which returns "" both for an empty value and for a key absent from fieldValues. **Fix:** In PlanBulkRows, when the ticket is cached but ticket->fieldValues has no entry for the field, skip an add / remove row with a reason ('this field is not loaded in the current view') or fetch the … *open (Issue #3083)*
- **F4 · #1716 (d82a6b1d) · `Source/Core/src/Commands/CommandPaletteUi.cpp:391`** · **userVisible** — drainPendingDispatch runs every command handler on the UI thread inside SmatchetUI::Draw. users.search, users.watchers, users.votes, fields.refresh_catalog, attach.download_preview and app.check_updates do blocking network I/O in the handler and neither they nor the services they call check the … **Fix:** Run these six handlers on a tracked background task when ctx.Threading->IsOnUiThread() && HasFrameLoop(), and post the outcome back as a toast, as ticket.create and ticket.set_field_bulk do *open (Issue #3092)*
- **F5 · #48 (d7c94e1e) · `Source/Core/src/Commands/CommandRegistry.cpp:426`** · **userVisible** — SaveRecents does a synchronous fopen/fwrite/fclose on the UI thread. Its only caller is CommandPaletteUi::drainPendingDispatch, which runs at the top of CommandPaletteUi::Draw, so every successful palette command writes a file inside a render frame. **Fix:** Snapshot the recents under the mutex and write them on a background task (coalesced, via fileio::WriteFileAtomically), flushing at shutdown. *fixed (f2a39a6d0 on develop)*

**HIGH (12)**

- **F6 · #1801 (4b47a0d5) · `Source/Core/src/AdfToMarkdown.cpp:621`** · **userVisible** — EmitAdfCodeBlock indents the opening and closing fences by listIndent but writes the code text without indentation. Inside a list item the first code line then ends the list item and the fence, so the Markdown no longer describes the same document. **Fix:** Insert the list indent at the start of every line of the code text, including after newlines that span text nodes, and add an ADF-Markdown-ADF test for a code block in a list item. *open (Issue #3086)*
- **F7 · #163 (dd703ab7) · `Source/Core/src/AiAssistantController.cpp:387`** · **userVisible** — Each turn sends only the current prompt. BuildChatPayload pushes exactly one user message into chatReq.History, and neither Request nor Submit carries earlier turns. **Fix:** Snapshot the prior user/assistant turns on the UI thread in DispatchAiSend (bounded by count and bytes), carry them in Request, and prepend them to chatReq.History. *open (Issue #3088)*
- **F8 · #1229 (23e36c1f) · `Source/Core/src/AiEndpointSanitize.cpp:423`** · **userVisible** — A rejected base URL becomes an empty BaseUrl. For OllamaOpenAiCompat and DeepSeek the client is OpenAiClient, so the turn or probe goes to https://api.openai.com with that provider's key and the prompt context. **Fix:** Fail closed: have BuildClientConfig and both probes return the rejection, abort the turn or probe, and show EndpointVerdictDescription. Never fall back to another vendor's host. *open (Issue #3082)*
- **F9 · #1616 (8ad9f24d) · `Source/Core/src/AiPrefsTestConnectionPure.cpp:28`** · **userVisible** — The probe resolves the OllamaOpenAiCompat model from AiModelOpenAi, which is the field the Preferences 'Model' input writes and the validator checks. **Fix:** Make ResolveChatModel and ResolveModelId return AiModelOpenAi for OllamaOpenAiCompat, correct the AiAssistantSystemPrompt.test.cpp:166 expectation, and have probe, CLI and live turn share one … *open (Issue #3090)*
- **F10 · #1686 (7059f7a5) · `Source/Core/src/AiRequestBuilder.cpp:56`** · **userVisible** — For OllamaOpenAiCompat with AiBaseUrl and AiOllamaBaseUrl both blank, BuildClientConfig returns an empty BaseUrl and OpenAiClient sends to https://api.openai.com. The DeepSeek branch below supplies its default, and the Test-connection path defaults this provider to http://127.0.0.1:1234. **Fix:** Default the blank case to the same local URL the probe uses (http://127.0.0.1:1234), from one shared default-URL helper, and add a BuildClientConfig test for compat with both slots blank. *open (Issue #3082)*
- **F11 · #2583 (08e6ac73) · `Source/Core/src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp:739`** · **userVisible** — A live ticket.create that fails because the tracker is unreachable is not queued. The command calls CreateIssueAsync (queueOnNetworkFailure=false), also on the inline path at line 795, while the New issue and bulk-import UIs use CreateOrQueueIssueAsync and every other write in this file queues … **Fix:** Expose CreateOrQueueIssueAsync on IAppTicketMutations, use it on both paths, and report QueuedOfflineId > 0 as {queued:true, offlineId} / the 'Queued Offline' toast. *open (Issue #3093)*
- **F12 · #1293 (80458e14) · `Source/Core/src/Commands/Builtin/BuiltinCommands_Ui.cpp:53`** · **userVisible** — AdjustFontSize changes g_ui.cfg.FontSizePt and enqueues the WHOLE g_ui.cfg without checking g_ui.cfgInitialized. When a zoom command runs before the first drawn frame, g_ui.cfg is still default-constructed, so the save overwrites the user's settings file with defaults and clears the tracker URL, … **Fix:** When the live config is not loaded, take the size from ConfigManager::Load() and write only font_size_pt (WriteLiveConfigKey with LiveConfig, as app.set_readonly does) *open (Issue #3091)*
- **F13 · #1729 (14a99a4b) · `Source/Core/src/Commands/Scenarios/CellEditBurstScenario.cpp:72`** · **userVisible** — The perf scenario dispatches debug.grid.edit-burst against whatever backend the session has. With no `issue` argument it takes the first ticket of the active grid and sends a real field commit. **Fix:** Refuse to run unless the backend is absent or a fixture (or an explicit issue plus an opt-in flag is given), or drive the burst through a no-op commit seam. *open (Issue #3095)*
- **F14 · #2443 (8cf3bb91) · `Source/Core/src/Commands/ViewCommands.cpp:190`** · **userVisible** — ActivateViewAndSync (view.next / view.previous, and view.activate which now shares it) syncs with the previous view's query. It calls app.SyncWithBackend(nullptr, &store) without first copying the new view's Jql/Fields into g_ui.cfg. **Fix:** After Activate, take views.GetActiveView(), copy its Jql and Fields into g_ui.cfg and call SyncWithCurrentView(app, g_ui, views.GetStore(), true, SyncMode::Delta), as view.refresh_active does. *open (Issue #3084)*
- **F15 · #161 (592aa17f) · `Source/Core/src/CompactDateFormat.cpp:68`** · **userVisible** — A date-only tracker value (due/start/target date) is shown one day early for every user west of UTC. ParseDisplayTimePointCached turns 'YYYY-MM-DD' into UTC midnight; FormatShortLocalDate, FormatAbsoluteIso and FormatAbsoluteFriendly then print that instant in local time. **Fix:** When HasWallTime is false, format the parsed Year/Month/Day directly in all three formatters (keep them in ParsedDisplayTimePoint *open (Issue #3087)*
- **F16 · #140 (eeea5013) · `Source/Core/src/OpenAiClient.cpp:171`** · **userVisible** — Cancellation is polled only when response body bytes arrive, so a silent server makes Cancel, Esc and app shutdown wait for the first byte or the 10 minute total timeout. If the timeout ends the request, the turn is also reported as a transport error, not as cancelled. **Fix:** Pass a cpr::ProgressCallback that returns false when the token is set (as TrackerHttpUtils.cpp:408 does), and treat the request as cancelled when the token is set after it returns. *open (Issue #3089)*
- **F17 · #8 (42e5d917) · `Source/Core/src/Views.cpp:61`** · **userVisible** — Creating a view while the unsaved-query strip is up also saves the unconfirmed query over the original view. applyQueryToPaneView writes the typed query into the live ViewDefinition, the Save-as-new handler clears viewsDirty and the snapshot without restoring the confirmed query, and Views::Create … **Fix:** Fix at the root: keep the unconfirmed query outside ViewsStore, or make every Views::Save caller write the confirmed query as saveViewsKeepingConfirmedQuery does. *open (Issue #3085)*

**MEDIUM (74)**

- **F18 · #176 (2ef403e4) · `Source/Core/include/AiAssistantController.h:373`** · **userVisible** — The agents.md cache is keyed only on the two paths and the auto-discover flag, with no modification time or size, and the only invalidation is saving the Assistant preferences. Changes to the file's contents are never noticed; a missing file is cached as a valid empty result too. **Fix:** Include each resolved file's last-write time and size (or absence) in the cache key and stat them per turn on the worker. *open (Issue #3130)*
- **F19 · #289 (39b24516) · `Source/Core/include/AiAssistantController.h:378`** · **userVisible** — The model-change clear is posted by the worker after DispatchAiSend has already appended (and persisted) the new user message, so it wipes the message that triggered it. **Fix:** Do the clear on the UI thread before the new user message is appended (compare signatures in DispatchAiSend), or keep the current turn's message when clearing *open (Issue #3126)*
- **F20 · #1670 (9d8557c0) · `Source/Core/include/AppController.h:797`** · **userVisible** — RunFlatScriptAsync queues the job without a pane target. RunAutoScript latches job.target when the run is requested (#2260), but a flat script resolves the pane when the worker reaches it: LuaGetActiveTicketsBind and LuaGetTicketBind call LatchPendingActionTarget() at that moment and stamp it on … **Fix:** Latch LatchPendingActionTarget() into the job in RunFlatScriptAsync (and in ExecuteLuaTicketAction / ExecuteLuaGlobalAction) and have the ticket binds on that job's Lua state use the job's target, … *open (Issue #3045)*
- **F21 · #66 (5b740e92) · `Source/Core/include/AppController.h:850`** · **userVisible** — luaFieldCache_ holds one entry per (ticket id, field id), but the entry's validity also depends on intAvailWidth and isReadOnly, which differ per grid pane. **Fix:** Add the drawing pane's id to the cache key and make the per-ticket, per-field and scenario invalidation scans match the new key shape. *open (Issue #3143)*
- **F22 · #66 (5b740e92) · `Source/Core/include/AppController.h:865`** · **userVisible** — Cached Lua windows re-record only when luaWindowDataGen_ / luaProviderGen_ moves or the window is dirty. Changing the focused pane changes what smatchet.get_active_tickets() and get_ticket() return, but AppController::SetFocusedPane (AppController_PaneContexts.cpp:311) does not call … **Fix:** Call NotifyLuaTicketDataChanged() in SetFocusedPane when the focused pane id really changes. *open (Issue #3144)*
- **F23 · #1865 (9da59e59) · `Source/Core/include/AppController.h:964`** · **userVisible** — fields.refresh_catalog calls the one-argument RefreshFieldCatalog(cfg), which always fetches unscoped and then replaces the focused pane's project-scoped catalog. **Fix:** Have the command refresh with the focused pane's pinned project (GetFieldCatalogProjectKey()), latched together with the pane, and add a test that starts from a scoped catalog. *open (Issue #3145)*
- **F24 · #1138 (49932ed8) · `Source/Core/include/AppController.h:1516`** · **userVisible** — ClearPaneUserActivity looks up the pane's backend when the cancel is raised, while FetchPaneUserActivity latched the backend when the scan began. **Fix:** Remember the backend the fetch latched and cancel that one (or pass the cancel token into FetchUserActivity), and call ClearUserActivity() in RetireBackend. *open (Issue #3146)*
- **F25 · #986 (5d2a2426) · `Source/Core/include/AppController.h:1920`** · **userVisible** — The contract says the focus-switch path compares GetPaneLastSyncedJql with the adopted view's saved JQL and re-kicks on a mismatch (view edited after the context synced) instead of adopting stale rows. **Fix:** When the pane is sync-live and its last synced JQL differs from the adopted view's JQL, kick the sync and stamp RecordPaneSyncKick even when the active view id already matches. *open (Issue #3149)*
- **F26 · #2599 (32fd602c) · `Source/Core/include/AppController.h:1971`** · **userVisible** — A same-site pane created before the default pane has users keeps an empty roster, and focusing it neither seeds nor fetches one. The source of the copy is always the default pane, so a pane opened while another pane holds the roster also starts empty. **Fix:** Apply SetAvailableUsers and the store seed to every live context with the same CacheBackendKey, or keep one roster per site key. Also seed a pane that is created or focused with an empty roster. *open (Issue #3148)*
- **F27 · #2547 (1313841d) · `Source/Core/include/AppController.h:2683`** · **userVisible** — FinishStartupCacheOpen_ on the Retry path (StartReopenLocalCache) replaces the session's memory-only cache with a different cache and then re-reads every pane from it, without carrying the session's rows over or re-arming the panes' syncs. **Fix:** In FinishStartupCacheOpen_, when isReopen and the open failed, keep the existing memory-only cache and skip the pane re-reads. *open (Issue #3147)*
- **F28 · #2473 (2a1d4b00) · `Source/Core/include/SpreadsheetState.h:98`** · **userVisible** — The selection mirror holds bare issue ids with no tracker site, and nothing resets it when a pane moves to another backend or site. The next Remap selects the issues of the new site that have the same keys. **Fix:** Remember the pane's cache backend key (ctx.cacheBackendKey, already resolved in drawActiveProjectGridRows before the remap) with the selection. *open (Issue #3160)*
- **F29 · #2473 (2a1d4b00) · `Source/Core/include/SpreadsheetState.h:152`** · **userVisible** — Remap calls RestoreKeptRows, which rebuilds Rows from KeepIssueIds but leaves the ids that are no longer shown in the set (it is emptied only when no kept id is shown). KeepRows is set equal to Rows, so SyncRows then returns early and the hidden ids stay. **Fix:** In Remap, after RestoreKeptRows, reduce KeepIssueIds to the ids of the rows found, and reduce RangeIssueIds / RangeFieldIds to the members found. *open (Issue #3159)*
- **F30 · #6 (b4efb79d) · `Source/Core/include/StringUtil.h:240`** · **userVisible** — CompareIssueKeyNatural only splits at the last '-', so it has no numeric part for GitHub ids, which have the form owner/repo#N (GitHubIssueSearchMapping.cpp ResolveTicketId). Those ids fall back to a plain string compare. **Fix:** Also split at the last '#' when an all-digit tail follows it, and add GitHub ids to TicketGridModelKeySort.test.cpp. *open (Issue #3161)*
- **F31 · #2248 (93d50a09) · `Source/Core/src/AdfToMarkdown.cpp:384`** · **userVisible** — In a list item inside a table cell, every paragraph is emitted into the same buffer with no separator, so a second paragraph is glued to the first. **Fix:** Write a separator (`<br>` or a space) between paragraphs of the same list item, or report the extra paragraph in `dropped`. *open (Issue #3132)*
- **F32 · #1801 (4b47a0d5) · `Source/Core/src/AdfToMarkdown.cpp:621`** · **userVisible** — The code text is written between fixed three-backtick fences without checking whether the code itself contains a line of three or more backticks. Such a line closes the block early, and nothing is reported as lossy. **Fix:** Use a fence one backtick longer than the longest backtick run in the code (minimum three), for both the opening and closing fence. *open (Issue #3131)*
- **F33 · #168 (339eb241) · `Source/Core/src/AgentsMdLoader.cpp:97`** · **userVisible** — ReadFileBytes opens the UTF-8 string with a narrow std::ifstream. On Windows that path is read in the ANSI code page (the app declares no UTF-8 active code page), while fs::canonical and fs::exists just before it treat the same string as UTF-8. **Fix:** Open with ghc::filesystem::ifstream(fs::path(path), std::ios::binary) and log a warning when an existing file cannot be opened. *open (Issue #3129)*
- **F34 · #168 (339eb241) · `Source/Core/src/AgentsMdLoader.cpp:119`** · **userVisible** — The 64 KB cap cuts the file at a raw byte offset, which can split a UTF-8 character; files that are not UTF-8 are also passed through unchecked. **Fix:** Trim the truncated body back to a UTF-8 character boundary and replace invalid sequences before returning it, or dump the request body with error_handler_t::replace. *open (Issue #3128)*
- **F35 · #289 (39b24516) · `Source/Core/src/AiAssistantController.cpp:81`** · **userVisible** — GetActiveProviderName returns the client class name captured when the client was built, not the configured provider. OpenAiClient returns 'openai' for OpenAI, DeepSeek and OpenAI-compatible local servers, and the cache is only refreshed inside RunRequest. **Fix:** Build the displayed name from AiClientFactory::ProviderToString of the current config's provider, and update it when Preferences are saved. *open (Issue #3127)*
- **F36 · #163 (dd703ab7) · `Source/Core/src/AiAssistantController.cpp:195`** · **userVisible** — When a queued turn was cancelled before the worker picked it up, WorkerLoop only sets state_ and continues. No callback is posted to the UI, and the panel's Cancel button and Esc only call ctrl->Cancel(), relying on the error callback to clear assistantInFlight. **Fix:** In the pre-cancel branch, invoke MakeOnError(req.TurnGen) with WasCancelled=true before continuing. Add a test that cancels a turn queued behind a blocked one and checks in-flight is cleared. *open (Issue #3125)*
- **F37 · #163 (dd703ab7) · `Source/Core/src/AiAssistantController.cpp:408`** · **userVisible** — MakeOnDelta uses only IsFinal and drops AiStreamDelta::FinishReason; no other product code reads it. The clients fill it with 'length'/'max_tokens' (reply cut at the token limit) and 'eof' (stream ended with no terminal event). Such a reply is committed to history and persisted as if complete. **Fix:** Capture FinishReason in the final task. For length/max_tokens/eof/content_filter append a visible marker or set AssistantLastError, and for an empty final show a 'no reply text (reason)' notice … *open (Issue #3133)*
- **F38 · #163 (dd703ab7) · `Source/Core/src/AiAssistantController.cpp:420`** · **userVisible** — When a newer turn supersedes one that is streaming, the stale callbacks return early but the older turn's partial text stays in AssistantStreamBuf. The panel's Send path clears the buffer, but AppController::PromptAi (Lua ai.prompt) only bumps the turn generation and submits. **Fix:** Track which turnGen owns AssistantStreamBuf and clear it (or commit the old partial) when the first delta of a different turn arrives. Also have PromptAi reject or cancel while a turn is in flight. *open (Issue #3135)*
- **F39 · #163 (dd703ab7) · `Source/Core/src/AiAssistantController.cpp:508`** · **userVisible** — On a non-cancel error the partial reply already on screen is thrown away: the else branch sets the error strip and clears AssistantStreamBuf without committing the text to history. The cancel branch just above keeps the same partial text, so a network failure loses what a deliberate stop would keep. **Fix:** When text is present on error, commit it as an assistant message with an '[interrupted]' suffix through the same push and EnqueueAppendAndTrim path as cancel, then set the error strip. *open (Issue #3134)*
- **F40 · #174 (8ba3dc3b) · `Source/Core/src/AiModelCatalog.cpp:12`** · **userVisible** — KnownModels(OllamaOpenAiCompat) returns the OpenAI cloud catalog, but its consumers are written for an empty one. RenderProviderCredentials says 'OllamaOpenAiCompat keeps an empty catalog', and RenderModelPicker auto-seeds catalog[0] when the model is empty. **Fix:** Return an empty catalog for OllamaOpenAiCompat, as for OllamaNative, and change the AiModelCatalog test that pins the shared list. *open (Issue #3136)*
- **F41 · #1347 (f2113f4c) · `Source/Core/src/AiPrefsValidator.cpp:147`** · **userVisible** — CheckBaseUrls does not check the URL the active provider will use, though its comment and the PR say Preferences rejects exactly what a real request would. AiDeepSeekBaseUrl is never validated, and neither is AiOllamaBaseUrl when OllamaOpenAiCompat falls back to it. **Fix:** Resolve the effective URL per provider as BuildClientConfig does (compat falls back to AiOllamaBaseUrl, DeepSeek uses AiDeepSeekBaseUrl), validate only that one, and add a DeepSeek base-URL field key. *open (Issue #3137)*
- **F42 · #169 (1b455058) · `Source/Core/src/AnthropicClient.cpp:275`** · **userVisible** — A 2xx response that ends without `message_stop` is reported as a successful final delta (FinishReason "eof"), even if no SSE event was ever decoded. A non-SSE 200 body, a stream closed early at a clean HTTP boundary, and a parser that hit its 4 MiB overflow cap all become a normal finished reply. **Fix:** On a 2xx with sawFinal false, call onError for Anthropic. For OpenAI and Ollama, at least report an error when no event was decoded. *open (Issue #3139)*
- **F43 · #1653 (1ec340c9) · `Source/Core/src/AppController_Init.cpp:397`** · **userVisible** — InitBackends picks the tracker from a fresh ConfigManager::Load() with no CLI overrides and never uses the backendType given to Initialize. That argument only seeds a cache key which line 465 overwrites. **Fix:** Keep the CLI tracker override process-wide, so every ConfigManager::Load() applies it the way SMATCHET_BACKEND_TYPE is applied, and make sure a config save does not write it to disk. *open (Issue #3150)*
- **F44 · #1653 (1ec340c9) · `Source/Core/src/AppController_PaneContexts.cpp:411`** · **userVisible** — When the pane's viewId is not in the bucket read from disk, the loop at lines 411-425 ends without a match and the kick keeps the caller's JqlQuery and SelectedFields, which are the focused view's. **Fix:** When viewId is not in the bucket, take Jql and Fields from FindActiveViewOrFirst(views), set ActiveViewId to it and log a warning. *open (Issue #3152)*
- **F45 · #1653 (1ec340c9) · `Source/Core/src/AppController_PaneContexts.cpp:950`** · **userVisible** — The change-probe apply diffs and merges the fetched rows against the roster as it is at apply time, with no check that the user edited a row after the probe was issued. **Fix:** Record a per-row local-edit sequence or time (the refresh gate's saved rows already carry an order) and skip probe rows edited since the probe was issued. *open (Issue #3151)*
- **F46 · #2572 (cd7d1310) · `Source/Core/src/AppController_PaneOwnedPersist.cpp:241`** · **userVisible** — A Drop that empties a pane's owned set is saved as a null entry, which the drain writes as no row at all. After a restart the pane is therefore 'never recorded' instead of 'recorded, empty', and ReadPaneRosterFromCache_ falls back to the whole site namespace (DecidePaneRosterRead(!hasOwned) = … **Fix:** Save the emptied state as an explicit empty set for that key ({"v":1,"ids":[]}, a pointer to an empty vector instead of null at lines 241 and 265), accept an empty set as readable in … *open (Issue #3153)*
- **F47 · #2156 (027e8a16) · `Source/Core/src/Commands/AppViewCommands.cpp:60`** · **userVisible** — The bottom-panel branch decides only from IsPanelVisible(), and Collapse() discards CollapseEdgePanel's 'leftovers' result. When a window outside the closable registry is docked in the panel, hide closes the registered tabs, the panel stays visible, and the command still returns open:false. **Fix:** Return the leftovers verdict from Collapse and report the live state; let show/toggle call Expand when remembered tabs exist even though the node is still visible. *open (Issue #3098)*
- **F48 · #1834 (c0fd3ac4) · `Source/Core/src/Commands/AppViewCommands.cpp:144`** · **userVisible** — issue.quick_create.open always sets quickCreateOpenLatch, even when the popup is already open. The next draw runs SeedOnOpen, which replaces quickCreateDraft with the last-ticket heuristics. **Fix:** If showQuickCreateIssue is already true and no args were passed, only refocus the window; seed only on a closed-to-open transition or when args are given. *open (Issue #3097)*
- **F49 · #2035 (52640de2) · `Source/Core/src/Commands/Builtin/BuiltinCommands_Debug.cpp:178`** · **userVisible** — debug.log_tail copies raw log messages into the JSON result, and the MCP layer serializes the envelope with a strict dump() (McpPlugin.cpp DispatchRegistryToolsCall and the JSON-RPC twin). One ring entry that is not valid UTF-8 makes dump() throw type_error.316, so the whole reply is lost. **Fix:** Sanitize message to valid UTF-8 before building the row, or serialize command envelopes with error_handler_t::replace in the MCP layer, which fixes every command. *open (Issue #3101)*
- **F50 · #2296 (17db0fe2) · `Source/Core/src/Commands/Builtin/BuiltinCommands_Debug.cpp:327`** · **userVisible** — debug.lua_log_test registers sinks that push_back into plain std::vectors with no lock, and never removes them. AppController::Impl::LuaLogInfoBind invokes the same sinks from the UI thread and from the automation worker, and StringSinkList::InvokeAll calls them without holding its lock. **Fix:** Guard the captured vectors with a mutex held in the shared capture state, copy them under it, and stop capturing when the command returns (an 'active' flag at least, or a removable sink handle). *open (Issue #3099)*
- **F51 · #1578 (176e59f3) · `Source/Core/src/Commands/Builtin/BuiltinCommands_Debug.cpp:545`** · **userVisible** — debug.window.screenshot returns Success with the path as soon as the request flag is set. The PNG is written later in the main loop, and a failure there is only logged (WriteCapturePng / HandleScreenshotRequest), so the caller is told a file exists when it does not. **Fix:** Create the parent directory after confinement, and report completion truthfully: wait for the capture result off the UI thread, or return a 'pending' state that can be queried. *open (Issue #3100)*
- **F52 · #100 (3e5c0669) · `Source/Core/src/Commands/Builtin/BuiltinCommands_Sync.cpp:355`** · **userVisible** — sync.fetch_active_view always returns Success. AppController::FetchIssuesForActiveView returns a default empty pack, with no FetchError, when the focused pane has no backend or the cache pointer is null, so nothing in the reply says that no fetch happened. **Fix:** Set FetchError in FetchIssuesForActiveView when there is no backend or cache, and return Failure(BackendError, pack.FetchError) with the transient flag when a fetch error came with no tickets. *open (Issue #3102)*
- **F53 · #2523 (3bafaa0e) · `Source/Core/src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp:237`** · **userVisible** — ticket.set_fields latches the target pane once but looks each field up in the pane that is focused at that moment. FindFieldSnapshotById resolves fieldCatalog() = focusedContext().fieldCatalog on every iteration, and iterations are separated by tracker round-trips. **Fix:** Resolve all fields before the first write, or add a lookup that takes the latched PendingActionTarget's pane and use it here (and for the lookup-then-latch pairs in set_field, transition and … *open (Issue #3103)*
- **F54 · #667 (993827a4) · `Source/Core/src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp:251`** · **userVisible** — ticket.set_fields always returns CommandResult::Success, even when every field failed. Callers that read the envelope see ok:true, and the palette treats ok as done: it closes and shows nothing. **Fix:** Return a Failure carrying the per-field results in Details when no field succeeded, and put failed / saved counts in the data (with a visible notice in the palette) on partial failure. *open (Issue #3106)*
- **F55 · #2432 (60e4ea0e) · `Source/Core/src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp:366`** · **userVisible** — Bulk add / remove computes every row's full replacement set once, before the first write, and sends it as a set-replace much later. RunBulkRows does not recompute from the current cached value, and BuildFieldEditRequest_ captures the conflict base at submit time, so the base can be newer than the … **Fix:** Recompute the add / remove merge from the target pane's current snapshot immediately before each row is submitted, or carry the plan-time value as the row's conflict base. *open (Issue #3104)*
- **F56 · #2583 (08e6ac73) · `Source/Core/src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp:675`** · **userVisible** — An ambiguous create failure (IssueCreateResult::ReplayMayDuplicate: timeout or 5xx after the request went out, or 'created, key unknown') is reported as a plain 'Create failed'. **Fix:** When IsAmbiguousCreateFailure(r), put kAmbiguousCreateHint in the Failure hint, add a data flag, and append the hint to the toast. *open (Issue #3105)*
- **F57 · #48 (d7c94e1e) · `Source/Core/src/Commands/Command.cpp:101`** · **userVisible** — ParamTypeJsonName maps ParamType::Json to "object", so BuildJsonSchema publishes array-only parameters as objects: ticket.set_field_bulk ids (required) and values, view.set_column_order order (required), view.create / view.update fields and columns, and the automation script ids. **Fix:** Add ParamType::JsonArray (or a schema-type override on ParamSpec) for the array parameters, and publish Json without a 'type', or with ["object","array"], otherwise. *open (Issue #3108)*
- **F58 · #48 (d7c94e1e) · `Source/Core/src/Commands/CommandPaletteUi.cpp:348`** · **userVisible** — Each argument field is a fixed 256-byte buffer given to InputTextWithHint without CallbackResize. The pinned ImGui (1.92.8 WIP) truncates an insertion that does not fit instead of refusing it, and the form gives no cue, so long free text is cut at 255 bytes and the cut text is submitted. **Fix:** Back the fields with a growable buffer (CallbackResize on std::string), or detect a full buffer and block Run with a message. *open (Issue #3107)*
- **F59 · #2433 (a109513f) · `Source/Core/src/Commands/CommandPaletteUi.cpp:420`** · **userVisible** — On r.Ok the drain ignores r.Data and closes the palette, so nothing a command returns is shown. Some handlers report a failure inside a successful envelope: app.check_updates returns Success with ok:false and error, and fields.refresh_catalog returns Success with ok:false and error. **Fix:** After a successful dispatch, inspect r.Data: show data.error / ok:false through dispatchError_ and keep the palette open, and show a short outcome toast for queued writes and for commands whose … *open (Issue #3109)*
- **F60 · #1716 (d82a6b1d) · `Source/Core/src/Commands/CommandPaletteUi.cpp:861`** · **userVisible** — One Enter press can dispatch two different rows. handleListNavigation latches filtered_[selected_], then in the same frame ImGui's keyboard nav activates the Selectable that holds the nav cursor, and this branch sets selected_ = i and calls dispatchSelected again, overwriting the latch. **Fix:** Take one Enter path: submit the row Selectables with ImGuiItemFlags_NoNav, or accept row activation only from the mouse, or return focus to the search box after a blocked click. *open (Issue #3111)*
- **F61 · #48 (d7c94e1e) · `Source/Core/src/Commands/CommandRegistry.cpp:157`** · **userVisible** — An Int argument that arrives as a string is accepted after std::stoll without checking that the whole string was consumed, so trailing text is dropped silently; Number (std::stod, line 185) has the same gap. The palette argument form always sends strings. **Fix:** Use the stoll/stod position out-parameter and fail with 'expected integer/number (parse failed)' when anything but trailing whitespace remains. *open (Issue #3110)*
- **F62 · #1004 (dc2bc77d) · `Source/Core/src/Commands/PaneCommands.cpp:132`** · **userVisible** — pane.focus (and pane.next/pane.prev at lines 159-160) assume the desktop pane host consumes gridPaneFocusReassigned. In the mobile shell drawGridPaneWindows never runs: drawEmbeddedFocusedGrid (SmatchetMobileShellUi.cpp:219) calls syncFocusedPaneWithActiveView with focusSwitched=false. **Fix:** In drawEmbeddedFocusedGrid consume d.gridPaneFocusReassigned and pass it as focusSwitched, or have the pane focus commands fail while the mobile shell is active. *open (Issue #3116)*
- **F63 · #1485 (29b0ada5) · `Source/Core/src/Commands/PaneCommands.cpp:230`** · **userVisible** — The add handler overwrites d.paneAddRequest without checking that a request is already waiting. The latch holds one request and is consumed only at the end of the frame. pane.reopen in the same file has this guard; pane.new, pane.duplicate and pane.split do not. **Fix:** Queue add requests, or at least return the same HandlerError as pane.reopen when paneAddRequest.sourceId is not empty. *open (Issue #3118)*
- **F64 · #1004 (dc2bc77d) · `Source/Core/src/Commands/PaneCommands.cpp:387`** · **userVisible** — pane.rename reports success on the bootstrap pane but the tab label never changes. drawActiveProjectWindow (SmatchetActiveProjectGridUi.cpp:315-316) always names the pane with id "main" "Smatchet - Active Project" and ignores pane.title. Only extra panes use the title in their window name. **Fix:** When titleOverridden is set, build the main pane's window name as title + "###Smatchet - Active Project" while keeping the existing ImGui id and dock settings, or return a failure for the main pane … *open (Issue #3117)*
- **F65 · #1485 (29b0ada5) · `Source/Core/src/Commands/PaneCommands_detail.cpp:24`** · **userVisible** — DecidePaneAddRequest copies viewArg only when backendArg is not empty, so pane.new with a view but no backend silently drops the view and still succeeds. **Fix:** Set decision.Request.targetViewId = viewArg whenever acceptBackend is true, including when backendArg is empty, and add a case to PaneAddRequest.test.cpp. *open (Issue #3119)*
- **F66 · #1513 (95a05a63) · `Source/Core/src/Commands/Scenarios/AiAssistantSendScenario.cpp:201`** — S5 is stated as 'server drops mid-stream -> onError' (file header, test-ai-assistant.sh), but the pass condition also accepts finalSeen. A client that reports a truncated answer as a normally finished one therefore passes the transport-down check. **Fix:** Require r.errorFired && !r.finalSeen && !r.wasCancelled for TransportDrop, and correct the comments in the scenario and the script. *open*
- **F67 · #334 (c276d884) · `Source/Core/src/Commands/Scenarios/AiChatHistoryRenderScenario.cpp:177`** — OnFinish returns whatever rows exist and never checks that the history turns were drawn. DrawHistoryArea skips every turn when BeginChild("##AiAssistantHistory") returns false (panel too short or clipped), and the whole panel body is skipped when its dock tab is inactive. **Fix:** Set the panel/window size so the history child is visible, fail the scenario (ok=false or an error) when ai_chat.history.render_turn was never sampled after warmup, and recapture the CI baseline. *open*
- **F68 · #334 (c276d884) · `Source/Core/src/Commands/Scenarios/AiChatHistoryRenderScenario.cpp:203`** · **userVisible** — Restore() overwrites g_ui.assistantHistory with the copy taken at OnStart, so any real turn added while the scenario ran disappears from the panel until restart. It is not data loss: with hydrated forced true, the turn is still stored in SQLite through chat_persist. **Fix:** Refuse to start in OnStart (outErr) while g_ui.assistantInFlight is true, and block Send during the run; or render the bench rows from a separate history instead of swapping the live one. *open (Issue #3114)*
- **F69 · #334 (c276d884) · `Source/Core/src/Commands/Scenarios/AiChatHistoryRenderScenario.cpp:205`** · **userVisible** — The scenario saves and restores the hydration flag without regard to a history load that is pending or completes during the run. HydrateFromConfigOnce loads the stored chat once per cache-open generation and posts it to the main thread, replacing g_ui.assistantHistory and setting hydrated=true. **Fix:** Fail OnStart with a clear outErr when assistantHistoryHydrated is false (cache still opening or load in flight), so the scenario only runs over a settled history. *open (Issue #3115)*
- **F70 · #1529 (274497e1) · `Source/Core/src/Commands/Scenarios/AttachmentPreviewOpenScenario.cpp:59`** — The scenario describes itself as the regression guard for the off-UI-thread attachment download and its output says an inline download 'would surface as ok_p99=false', but it never opens an attachment (OnFrame only samples the last frame's top scope). **Fix:** Drive an attachment open against a fixture backend with a delayed download, or drop the regression claim and stop mapping the preview UI to this scenario. *open*
- **F71 · #1492 (5f0db76b) · `Source/Core/src/Commands/Scenarios/InteractiveGridStressScenario.cpp:131`** · **userVisible** — The eight synthetic panes go into g_ui.gridPanes like user panes, and every focus or identity change marks the pane set dirty, so the 500 ms debounce writes them to smatchet_panes.json. **Fix:** Keep scenario panes out of PersistPanes (a transient flag on GridPane), or cancel the active scenario before the session is torn down and persist the restored set. *open (Issue #3113)*
- **F72 · #1492 (5f0db76b) · `Source/Core/src/Commands/Scenarios/InteractiveGridStressScenario.cpp:175`** — The pane-focus switches (lines 142, 162 and 175) set focusedPaneId and gridPaneFocusReassigned but not requestActiveProjectFocus. drawGridPaneWindows then sees the pane that still holds ImGui focus reported two frames in a row, treats that as windowFocusMoved, and puts focusedPaneId back in the … **Fix:** Set g_ui.requestActiveProjectFocus = true (and selectTabFrames for a tabbed pane) with every focusedPaneId change, as pane.focus and pane.next do. *open*
- **F73 · #1492 (5f0db76b) · `Source/Core/src/Commands/Scenarios/InteractiveGridStressScenario.cpp:213`** · **userVisible** — Cleanup() erases the synthetic panes but does not restore the focused pane, cfg.TrackerType or the active view, and does not set gridPaneFocusReassigned. **Fix:** In OnStart save the focused pane id. In Cleanup, if a synthetic pane is focused, set focusedPaneId back to the saved pane (or the first surviving pane) and set gridPaneFocusReassigned and … *open (Issue #3112)*
- **F74 · #1183 (67098d12) · `Source/Core/src/Commands/Scenarios/MobileTextureGuardScenario.cpp:104`** — The three sub-steps all test the orphaned-command repoint (guard path 2). ForceContextLoss() has the same body as ForceTextureStuck(), and RearmDisabled() has no caller, so the negative control changes nothing. **Fix:** Make ForceContextLoss put an in-list texture with its pixels intact into the lost state and check afterwards that it has a valid id again. *open*
- **F75 · #1952 (2df7bb4e) · `Source/Core/src/Commands/Scenarios/UserInfoScreenshotScenarios.cpp:182`** · **userVisible** — The deferred unwind leaves g_ui.cfg pinned (GitHubPat, GitCommitRepos, GitHubOwner and GitHubRepo empty) from OnFinish until the next frame's RunPendingPostCaptureRestore, and a new scenario can start inside that window. **Fix:** Have ScenarioRunner::Start (or OnStart before its snapshot) run any pending post-capture restore first, or refuse to start while one is pending. *fixed (#2860)*
- **F76 · #2231 (1b85a392) · `Source/Core/src/Commands/ViewCommands.cpp:717`** · **userVisible** — view.set_column_order (and view.set_column_width at line 801) call Views::Update, which ends in Views::Save() and serializes the whole store, including a grid-search query the user has not confirmed. **Fix:** Apply the layout change in memory (keep NormalizeViewDefinition), bump the revision and arm g_ui.viewLayoutSaveAt, so saveViewsKeepingConfirmedQuery writes it. *open (Issue #3120)*
- **F77 · #6 (b4efb79d) · `Source/Core/src/Logger.cpp:277`** · **userVisible** — StopFileSinkWorkerLocked sets m_fileSinkShutdown and notifies m_fileSinkCv without taking m_fileSinkMutex, the mutex the worker's wait uses. **Fix:** Set m_fileSinkShutdown inside a lock_guard on m_fileSinkMutex, release it, then notify both condition variables and join. *open (Issue #3154)*
- **F78 · #184 (f61315ec) · `Source/Core/src/OpenAiClient.cpp:47`** · **userVisible** — Every request carries max_tokens. OpenAI's reasoning models (o-series, gpt-5 family) reject it with HTTP 400 and require max_completion_tokens, so those models cannot be used with this client. **Fix:** Send max_completion_tokens for OpenAI reasoning models and keep max_tokens for compatible servers, or retry once with the other name on that specific 400. *open (Issue #3141)*
- **F79 · #140 (eeea5013) · `Source/Core/src/OpenAiClient.cpp:87`** · **userVisible** — An error object sent as an SSE data event on a 200 stream has no 'choices', so it is dropped without a log line. SendStreaming then emits a normal final delta (finish 'stop' on [DONE], else 'eof' at lines 228-232). **Fix:** When the parsed object has an 'error' member, record the redacted message, mark the stream terminated without a success delta, and call onError after the request, as the two sibling clients do. *open (Issue #3140)*
- **F80 · #174 (8ba3dc3b) · `Source/Core/src/OpenAiClient.cpp:215`** · **userVisible** — The HTTP error body is never available here. The request is sent with a WriteCallback, and cpr 1.9.2 stores the body in response_string_ (r.text) only when no write callback is set (session.cpp:194-197). **Fix:** Collect a bounded prefix of the raw chunks in the write callback and pass that through RedactProviderErrorBody instead of r.text when the status is not 2xx. *open (Issue #3138)*
- **F81 · #1233 (8775fc35) · `Source/Core/src/P4Annotate.cpp:63`** · **userVisible** — P4RunCommand turns on scrubSensitiveEnv for every p4 child. IsSensitiveEnvName (SubprocessCapturePure.cpp:178) substring-matches PASSWD, so Perforce's own credential variable P4PASSWD is removed from the child environment. **Fix:** Keep P4PASSWD for the p4 child only: re-add it through opts.env in P4RunCommand when the parent has it (env entries apply after the scrub on both platforms). Do not whitelist it globally. *open (Issue #3155)*
- **F82 · #111 (52832d0d) · `Source/Core/src/P4AnnotateParse.cpp:41`** · **userVisible** — ParseAnnotateTextLine drops the source line's indentation. The separator before the code group is a greedy \s+ (same in the no-colon regex on line 42, and \s* on lines 39 and 43), so it consumes the one separator space plus all leading spaces and tabs of the code. **Fix:** Consume exactly one separator character before the code group in all four regexes and capture the rest verbatim; add indented-line tests. *open (Issue #3156)*
- **F83 · #2546 (1511cb5b) · `Source/Core/src/SmatchetLocalization.cpp:267`** · **userVisible** — The Recreate-database confirmation lists what will be deleted (cached issues, attachment copies and icons, queued offline writes) but omits the saved AI chat history. **Fix:** Name the saved assistant conversation in confirm_body, recreate_intro.help and recreate_tooltip (en and fr) and in the matching literals in SmatchetPreferencesUi_General.cpp. *open (Issue #3158)*
- **F84 · #244 (1b9a5758) · `Source/Core/src/SubprocessCapture.cpp:148`** · **userVisible** — A bare executable name is resolved with SearchPathW(nullptr, ...), and nothing in the repo calls SetSearchPathMode. In the Windows default mode SearchPathW looks in the current working directory before the system path. **Fix:** Call SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT) at startup, or search an explicit path list without the current directory (the plugin host has no main() … *open (Issue #3157)*
- **F85 · #1879 (2d347dbf) · `Source/Core/src/TicketGridSortPure.cpp:198`** · **userVisible** — IsTrackerDateOrDateTimeField falls through to an unanchored substring match on the field id and name (date, time, viewed, changed, ...) even when the catalog gives a known non-date type. **Fix:** In the undo recorder (IsRecordable and RecordBulkUndoEntry; IsRecordableChange once #2824 lands) decide 'date' from the known date ids plus Type/Family, not from the name heuristic. *open (Issue #3162)*
- **F86 · #8 (42e5d917) · `Source/Core/src/Views.cpp:25`** · **userVisible** — A views file that exists but cannot be read or parsed is treated as a fresh profile and overwritten at once. LoadPersistentViewsFromDisk returns an empty PersistentViewsFile for 'no file', 'open/read failed' and 'does not parse' alike. **Fix:** Report missing, unreadable and malformed separately from the loader; for the last two, do not enqueue a write until the original has been moved aside, and tell the user. *open (Issue #2898)*
- **F87 · #1105 (5df223c7) · `Source/Mobile/Android/android_main.cpp:858`** · **userVisible** — APP_CMD_INIT_WINDOW reuses any non-null EGL context and does nothing when CreateSurface fails. If the context was lost while the app had no surface, HasContext() is still true, eglMakeCurrent in SmatchetAndroidEgl::CreateSurface fails with EGL_CONTEXT_LOST, and hasSurface stays false. **Fix:** When CreateSurface fails on an existing context, rebuild and retry once: RecreateAfterContextLoss when ImGui is ready *open (Issue #3142)*
- **F88 · #250 (c4e52c09) · `Source/Plugins/Whisper/GlobalHotkey_Win32.cpp:164`** · **userVisible** — The guard meant to skip only the hook's own synthetic key skips every event with LLKHF_INJECTED. Keys from the on-screen keyboard, remappers, remote-control tools and software KVMs are also injected, so onPress/onRelease never run for them. **Fix:** Tag the synthetic INPUTs with a private ki.dwExtraInfo value and skip only events whose KBDLLHOOKSTRUCT::dwExtraInfo matches it. *open (Issue #3123)*
- **F89 · #250 (c4e52c09) · `Source/Plugins/Whisper/GlobalHotkey_Win32.cpp:195`** · **userVisible** — A synthetic VK_CANCEL (Break) down+up is injected on every accepted press, whether or not the hotkey uses Alt. The user's modifiers are physically held at that moment, so with a Ctrl-based hotkey without Alt the foreground application receives Ctrl+Break, which is not a benign key: a Windows … **Fix:** Inject only when impl->hk.mods contains kAlt (or kWin), and use a key with no meaning, such as the unassigned VK 0xE8, instead of VK_CANCEL. *open (Issue #3122)*
- **F90 · #1235 (5cfedbf8) · `Source/Plugins/Whisper/ModelDownloader.cpp:194`** · **userVisible** — On an HTTP error status the error reply's body is appended to <model>.bin.partial and the file is kept. The next Start resumes after that junk. No earlier partial is needed: an error on the very first attempt also leaves its body as the 'resume prefix'. **Fix:** On a non-200/206 status truncate the partial back to resumeFrom (or never write such bodies). Keep it after a transport error, because resume depends on it. *open (Issue #3121)*
- **F91 · #892 (1e085193) · `Source/Plugins/Whisper/WhisperPreferencesPage.cpp:718`** · **userVisible** — The end-to-end test worker cannot be cancelled: it sleeps 4 s, then runs a cloud POST (5 s connect, 60 s total timeout, no cancel callback) or whisper_full with no abort callback. **Fix:** Give the workers a stop flag set at closing: wait in short slices, pass a cpr progress/cancel callback and whisper abort_callback, and skip transcription once closing. *open (Issue #3124)*

### LOW (91), indexed by file

72 are `userVisible`, marked UV; they stay in this ledger and were not filed as Issues.

- `Source/Core/include/AiPrefsValidator.h` — #174:46 (F92, UV)
- `Source/Core/include/AppController.h` — #1138:1500 (F93, UV)
- `Source/Core/include/Commands/Scenarios/ScenarioScreenshotPath.h` — #1691:71 (F94)
- `Source/Core/include/GridPane.h` — #2639:156 (F95, UV), #2639:164 (F96, UV)
- `Source/Core/include/GridPaneEvictionPolicy.h` — #1014:27 (F97, UV)
- `Source/Core/include/SmatchetDefaults.h` — #994:28 (F98)
- `Source/Core/include/SpreadsheetState.h` — #2473:403 (F99, UV), #2494:456 (F100, UV)
- `Source/Core/include/ViewColumnsPure.h` — #2250:363 (F101, UV)
- `Source/Core/src/AiAssistantController.cpp` — #1691:412 (F102, UV), #334:451 (F103, UV)
- `Source/Core/src/AiContextBuilder.cpp` — #168:119 (F104, UV)
- `Source/Core/src/AiEndpointSanitize.cpp` — #1229:328 (F105, UV), #1229:349 (F106, UV)
- `Source/Core/src/AiModelCatalog.cpp` — #174:23 (F107, UV)
- `Source/Core/src/AiNdjsonParser.cpp` — #176:38 (F108, UV)
- `Source/Core/src/AiPrefsTestConnection.cpp` — #2005:42 (F109)
- `Source/Core/src/AiPrefsTestConnectionPure.cpp` — #1616:84 (F110)
- `Source/Core/src/AiSseParser.cpp` — #176:44 (F111, UV)
- `Source/Core/src/AnthropicClient.cpp` — #169:28 (F112, UV)
- `Source/Core/src/AppController.cpp` — #334:365 (F113, UV)
- `Source/Core/src/AppController_HostIntegration.cpp` — #1749:53 (F114, UV), #1749:144 (F115, UV)
- `Source/Core/src/AppController_Init.cpp` — #2547:280 (F116, UV), #2547:374 (F117, UV)
- `Source/Core/src/AppController_PaneContexts.cpp` — #1653:761 (F118, UV), #1653:1061 (F119, UV)
- `Source/Core/src/AppController_PaneOwnedPersist.cpp` — #2572:191 (F120, UV)
- `Source/Core/src/Commands/AppViewCommands.cpp` — #1834:137 (F121, UV)
- `Source/Core/src/Commands/Builtin/BuiltinCommands_App.cpp` — #100:121 (F122, UV), #100:143 (F123, UV)
- `Source/Core/src/Commands/Builtin/BuiltinCommands_Attach.cpp` — #100:80 (F124, UV)
- `Source/Core/src/Commands/Builtin/BuiltinCommands_Automation.cpp` — #211:44 (F125, UV)
- `Source/Core/src/Commands/Builtin/BuiltinCommands_Debug.cpp` — #666:85 (F126, UV), #2035:208 (F127), #1578:497 (F128, UV)
- `Source/Core/src/Commands/Builtin/BuiltinCommands_Fields.cpp` — #2375:82 (F129, UV), #100:94 (F130, UV)
- `Source/Core/src/Commands/Builtin/BuiltinCommands_Meta.cpp` — #100:117 (F131, UV), #100:154 (F132, UV)
- `Source/Core/src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp` — #2432:358 (F133, UV), #2583:729 (F134, UV), #667:763 (F135, UV), #2583:792 (F136, UV)
- `Source/Core/src/Commands/Builtin/BuiltinCommands_UiTest.cpp` — #100:54 (F137)
- `Source/Core/src/Commands/CommandRegistry.cpp` — #2366:166 (F138, UV), #48:248 (F139, UV)
- `Source/Core/src/Commands/PaneCommands.cpp` — #1004:270 (F140, UV)
- `Source/Core/src/Commands/Scenarios/AiAssistantSendScenario.cpp` — #1513:167 (F141, UV)
- `Source/Core/src/Commands/Scenarios/AiAssistantStreamingHappyPathScenario.cpp` — #453:139 (F142, UV)
- `Source/Core/src/Commands/Scenarios/AiAssistantStreamingTransportDownScenario.cpp` — #453:153 (F143, UV)
- `Source/Core/src/Commands/Scenarios/AiChatHistoryRenderScenario.cpp` — #334:69 (F144), #334:82 (F145, UV)
- `Source/Core/src/Commands/Scenarios/ColdStartScenario.cpp` — #2584:66 (F146)
- `Source/Core/src/Commands/Scenarios/CommandPaletteFuzzyScenario.cpp` — #146:65 (F147, UV), #146:108 (F148, UV)
- `Source/Core/src/Commands/Scenarios/InteractiveGridStressScenario.cpp` — #1492:104 (F149)
- `Source/Core/src/Commands/Scenarios/ScenarioRunner.cpp` — #48:162 (F150), #48:163 (F151)
- `Source/Core/src/Commands/Scenarios/UiTestOutcomeFormat.cpp` — #1432:23 (F152), #1432:43 (F153)
- `Source/Core/src/Commands/Scenarios/UiTestScenario.cpp` — #1518:142 (F154), #77:414 (F155), #1432:439 (F156)
- `Source/Core/src/Commands/Scenarios/UserInfoScreenshotScenarios.cpp` — #1850:62 (F157, UV), #1850:209 (F158, UV)
- `Source/Core/src/Commands/Scenarios/WhisperAiAssistantAutosendScenario.cpp` — #343:306 (F159)
- `Source/Core/src/Commands/Scenarios/WhisperDictationScenario.cpp` — #2433:228 (F160)
- `Source/Core/src/CompactDateFormatPure.cpp` — #1343:97 (F161, UV)
- `Source/Core/src/Logger.cpp` — #9:333 (F162, UV), #9:336 (F163, UV)
- `Source/Core/src/MergeWatchNotifyPure.cpp` — #1609:95 (F164, UV)
- `Source/Core/src/P4AnnotateParse.cpp` — #111:52 (F165, UV)
- `Source/Core/src/SmatchetLocalization.cpp` — #1217:1031 (F166, UV), #467:1330 (F167, UV), #2670:1709 (F168, UV), #1614:2010 (F169, UV), #2441:2202 (F170, UV)
- `Source/Core/src/SmatchetTicketChangeNotifications.cpp` — #2024:95 (F171, UV)
- `Source/Core/src/SubprocessCapture.cpp` — #244:148 (F172, UV), #244:641 (F173, UV)
- `Source/Core/src/TicketGridSortPure.cpp` — #1879:93 (F174, UV)
- `Source/Mobile/Android/SmatchetAndroidImeBridge.cpp` — #1105:134 (F175, UV)
- `Source/Plugins/Whisper/ModelDownloader.cpp` — #1235:402 (F176)
- `Source/Plugins/Whisper/WhisperConsentGate.cpp` — #2433:159 (F177, UV), #2433:194 (F178, UV)
- `Source/Plugins/Whisper/WhisperPreferencesPage.cpp` — #892:485 (F179, UV), #892:662 (F180, UV), #892:718 (F181, UV)
- `Source/Plugins/Whisper/WhisperSetupBanner.cpp` — #250:276 (F182, UV)

## Batch 36 — Pass B part 3: local database, settings, MCP server and Lua (21 chunks, 2026-12-24) — 2 fixed elsewhere, 120 open

**This is a second look, not a new range. The frontier line in Batch 33 stays as it is.** Pass B reviews the surviving lines of every PR up to #2676 that CodeRabbit did not review, or reviewed only in part, ordered by risk.

Coverage: **11,600 surviving lines from 145 PRs in 21 chunks; 21 returned, 0 missing.** A PR can have more lines in later parts, so no PR is declared clean here. Net: **6 CRITICAL, 8 HIGH, 45 MEDIUM, 63 LOW** (122 findings, 118 `userVisible`). 54 Issues cover the defects at MEDIUM and above that are not already tracked.

**Method.** As in Batch 33, at the same baseline (develop `bd670e901`). Each chunk got two independent reviews by a top model at high effort (correctness; runtime and threading), then an adversarial check of every finding, then two skeptics on each CRITICAL and HIGH. The skeptics lowered one finding to MEDIUM. One CRITICAL (`LuaConsolePlugin.cpp:495`, saving a script on the UI thread) is rated by the fixed class in the review checklist and got no skeptic votes; the pause is not noticeable on a local disk. The code behind each CRITICAL and HIGH was read again before its Issue was filed. Nothing was run in the app; small test programs were used where a finding says so. Each finding was also compared with develop at `12e30ab19`, because several fixes merged after the baseline.

**Headlines.** On Windows, an account name with a non-ASCII letter makes the app close at every start (#3029). Changing an MCP setting while a tool call runs hangs the app for good (#3031). A Lua MCP tool leaves a dead callback in a shared list, which can crash the app (#3032). A nested Lua table passed to `create_issue` corrupts memory (#3037), and updating an issue from Lua overwrites its description and assignee with those of the last grid row (#3035). A script or an MCP client can upload any local file as an attachment (#3039). Quitting while a damaged database is rebuilt loses the queued changes (#3010, extended).

**Already known, confirmed again and not counted:** Lua scripts in a folder with a non-ASCII letter (#2903, #2904); `config.set` writes on the UI thread (#2891); `imgui.image` in a Lua script can send data to any web address (fix in open PR #2925); a Lua script leaves the sandbox through `_G` (fix in open PR #2925); a damaged old database blocks the import (#3019); an image whose header cannot be read is decoded without a size limit (fix in open PR #2925); an unreadable views or panes file is replaced (#2898); damage in the queue tables is not reported (#2993); saved secrets are erased after a decryption failure (#2953); the Lua error and log lists are changed from two threads (#2902); the MCP server accepts the origin `null`, so a web page can run commands when the token is switched off (fix in open PR #2925); the Scripts folder is scanned on the UI thread (#2906); the queue can be sent twice after a storage change (#3018).

### Actionable set — CRITICAL, HIGH and MEDIUM (59)

Shortened. The full text of all 122 is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl) (`batch: batch-36`).

**CRITICAL (6)**

- **F1 · #962 (472c2de3) · `Source/Core/include/Config/ConfigManager.h:1123`** · **userVisible** — SavePanesToDisk is synchronous file I/O called from the UI frame. DrainPanesSaveIfDue (SmatchetGridPaneWindows.cpp:99-104, called at line 272 of the per-frame pane pump) calls PersistPanes, which calls SavePanesToDisk. **Fix:** Queue the pane list on the config_save worker as a coalescing slot and flush it at shutdown. *open (Issue #3030)*
- **F2 · #144 (7e6762d6) · `Source/Core/src/AppController_LuaBindingsCore.cpp:297`** · **userVisible** — smatchet.create_issue, tracker.create_issue (line 302) and Ticket:set_field/transition (lines 83-114) are bound in InitLuaCore, so they also exist on the UI-thread main state with no UI-thread check. **Fix:** When host->IsOnUiThread(), refuse with an error that points to register_global_action / register_ticket_action (which run on the worker), or dispatch to a worker and deliver the result by callback. *open (Issue #3033)*
- **F3 · #144 (7e6762d6) · `Source/Core/src/AppController_LuaBindingsCore.cpp:333`** · **userVisible** — InitLuaCore binds the real mcp.register_tool on every per-job/per-call background sol::state. The glue stores the callback (a sol::protected_function owned by that temporary state) in the shared Impl::luaMcpTools_, replacing the same-named entry. **Fix:** In PrepareFreshLuaState override mcp.register_tool with a no-op (or a call-local sink, as ExecuteLuaMcpTool does) so only the main state writes luaMcpTools_. *open (Issue #3032)*
- **F4 · #97 (4e7e0d42) · `Source/Core/src/Config/ConfigManager_PathUtils.cpp:624`** · **userVisible** — GetPlatformSharedUserDataDirectory reads LOCALAPPDATA/APPDATA with GetEnvironmentVariableA, so it returns ANSI code-page bytes. Every consumer treats the result as UTF-8: Utf8ToWide in FileExists, LoadJsonFile and WriteFileAtomically, plus the strict nlohmann dump(4) in WriteConfigJson. **Fix:** Read with GetEnvironmentVariableW (sized buffer) and convert to UTF-8; same for GetModuleFileNameA in main.cpp:349, StandaloneAppBootstrap.cpp:125. *open (Issue #3029)*
- **F5 · #6 (b4efb79d) · `Source/Plugins/LuaConsole/LuaConsolePlugin.cpp:495`** · **userVisible** — SaveCurrentScript does synchronous file I/O on the UI thread from ImGui draw code (DrawRunButtonRow, DrawScriptsTab): WriteFileAll opens, truncates and writes the script, then RefreshScriptList(app, true) walks the Scripts directory. CRITICAL only by the checklist's fixed class **Fix:** Snapshot the body, write it on a worker, and continue the Run from the completion on the UI thread, with a 'Saving...' cue. *open (Issue #2905)*
- **F6 · #12 (02fe09e5) · `Source/Plugins/Mcp/McpPlugin.cpp:1225`** · **userVisible** — OnStop wakes only the SSE waiters, then svr.stop() + thread.join() waits for every in-flight pool worker (httplib listen_internal ends with task_queue->shutdown()). SyncMcpPluginWithConfig calls OnStop on the UI thread from the Preferences draw. **Fix:** Do the stop and join off the UI thread (retire the old plugin to a background joiner and start the new one when it finishes), or have the UI-thread stop pump the dispatcher while it waits. *open (Issue #3031)*

**HIGH (8)**

- **F7 · #66 (5b740e92) · `Source/Core/src/AppController_LuaBindings.cpp:256`** · **userVisible** — ui.invalidate_field_cache (and _for, line 257) erases luaFieldCache_ immediately on the UI thread. On a cache hit TryRenderCachedLuaField replays entry.cmds in place (AppController_LuaBindings_Draw.cpp:612-620), so a cell callback that calls it destroys the vector being iterated and the callback … **Fix:** Queue field-cache invalidation while a cell replay is active and drain it after ReplayCmdList returns. *open (Issue #3034)*
- **F8 · #1756 (cc9bbad0) · `Source/Core/src/AppController_LuaBindings_Tickets.cpp:132`** · **userVisible** — The table fallback calls LuaToJson(v), whose object branch recurses inside sol2's table for_each (Json/LuaJsonConvert.h). Each level leaves about three values on the Lua C stack, and neither sol2 2.20.6 nor this code calls lua_checkstack, so the depth cap of 64 is far above what the stack holds and … **Fix:** Call luaL_checkstack (or lua_checkstack and stop) on entry to every recursion level in LuaToJsonImpl, or collect the keys first and recurse after for_each has returned. *open (Issue #3037)*
- **F9 · #1756 (cc9bbad0) · `Source/Core/src/AppController_LuaBindings_Tickets.cpp:152`** · **userVisible** — issue_type_name / issuetypename sets only draft.IssueTypeName and leaves the IssueTypeId that BuildDraftFromLastTicket seeded from the last row or Settings. The payload builders prefer the id (JiraIssueMutation.cpp:842), so the requested type is ignored. **Fix:** Route the name through IssueTableSerializer::ApplyKeyValueToDraft(draft, "issuetype", val), and clear the inherited IssueTypeName when only issue_type_id is given *open (Issue #3036)*
- **F10 · #1756 (cc9bbad0) · `Source/Core/src/AppController_LuaBindings_Tickets.cpp:328`** · **userVisible** — The update path (existing_issue_key / issuekey / key in the spec) runs on a draft seeded by BuildDraftFromLastTicket (line 328), so the last grid row's inherited description, priority, assignee, labels, components (default inherit list) and parent stay in draft.FieldValues / ParentKey. **Fix:** Merge the spec into an empty IssueDraft first; if it carries an existing key (ExistingIssueKey or FieldValues['key']) submit only the spec's own fields, and apply the last-row seed only for a fresh … *open (Issue #3035)*
- **F11 · #97 (4e7e0d42) · `Source/Core/src/Config/ConfigManager_PathUtils.cpp:755`** · **userVisible** — LoadJsonFile returns the same empty object for 'no file', 'file could not be opened or read' and 'file does not parse'. Load and every read-modify-write save then treat an existing config as a fresh profile and write defaults over it. **Fix:** Already on develop through #2829 for the main config; the views file still lacks it (see a related finding). *fixed (#2829)*
- **F12 · #2547 (1313841d) · `Source/Core/src/Persistence/LocalCacheManager_Salvage.cpp:386`** · **userVisible** — Quitting the app while a corrupt cache is being rebuilt or repaired permanently skips the salvage of the offline queues. The abort (lines 385-387, 322-324) is caught inside the noexcept SalvageFromQuarantine_ and stored as a finished recovery, the constructor returns normally, and a valid empty … **Fix:** Store a 'salvage owed' marker (quarantined main and WAL path) in cache_meta before the working copy is made, clear it only when CopyAllSalvageTables ran to its end, and have the next open resume from … *open (Issue #3010)*
- **F13 · #6 (b4efb79d) · `Source/Plugins/LuaConsole/LuaConsolePlugin.cpp:495`** · **userVisible** — SaveCurrentScript writes the editor buffer over the file without checking that the file still holds what was loaded (diskSnapshot_). Every Run path (Run, Run on selected, hooks Run, Ctrl+Enter, F5) calls it first, even when the editor has no edits, so a run with a stale buffer silently destroys a … **Fix:** Skip the write when the buffer equals diskSnapshot_. When it is dirty, compare the current disk bytes (off the UI thread) with the loaded version and ask before overwriting. *open (Issue #3038)*
- **F14 · #1893 (19c35a64) · `Source/Plugins/Mcp/McpPlugin.cpp:1011`** · **userVisible** — GetLuaMcpTools() returns McpToolDefinition by value, and each one holds a sol::protected_function. Copying and destroying it on an httplib worker pushes and refs/unrefs in the callback's lua_State. luaMcpToolsMutex_ guards only the vector, not the UI-thread Lua state. **Fix:** Keep only name, description and parametersSchema in the shared list (no callback: ExecuteLuaMcpTool rebuilds it on a fresh state), and make GetLuaMcpTools return that type. *open (Issue #3032)*

**MEDIUM (45)**

- **F15 · #962 (472c2de3) · `Source/Core/include/Config/ConfigManager.h:1123`** · **userVisible** — SavePanesToDisk returns void and only logs a failed write. It does not call NoteConfigWriteOutcome, so TakeConfigWriteFailureNotice never raises the toast, and the caller cannot retry: DrainPanesSaveIfDue clears gridPanesDirty before the write. **Fix:** Return bool, call NoteConfigWriteOutcome(ok), and keep gridPanesDirty set with a backoff when the write fails. *open (Issue #3071)*
- **F16 · #2672 (d2de19d5) · `Source/Core/include/Config/TrackerConfigSaveQueue.h:56`** · **userVisible** — When the write in Save(S2) fails, the raw caller image goes back into the worker slot without the persisted-field repairs. If the hook owner unregisters before the retry, the pinned (cleared) values are written over the user's saved ones. This reopens #2047 on the requeue path. **Fix:** In ConfigManager::Save's failure branch call RequeueFailed(RepairedForSave(configIn), /*newChange=*/true). *open (Issue #3078)*
- **F17 · #73 (6e626b3c) · `Source/Core/include/LuaConsole.h:89`** · **userVisible** — ErrorItems has no cap and no de-duplication, and the panel submits every entry (text plus separator) each frame without a clipper. Cell-provider errors feed it once per (value, width, read-only, provider generation) change per cell, so it can grow by thousands of entries, and the error itself opens … **Fix:** Keep a bounded ring of recent errors (a few hundred), collapse identical consecutive messages into a count, and draw the list with ImGuiListClipper in a height-limited child. *open (Issue #3049)*
- **F18 · #334 (c276d884) · `Source/Core/include/Persistence/LocalCacheManager.h:345`** · **userVisible** — LoadChatMessages returns the newest `cap` rows whether or not they are pinned, while TrimChatMessages keeps `maxRows` unpinned rows plus every pinned row. The UI passes the same AssistantHistoryMaxRows to both (SmatchetAiAssistantUi.cpp:200 and :1161). **Fix:** Select every pinned row plus the newest `cap` unpinned rows, ordered by id ascending, to match the trim rule. Add a test that pins an old row, exceeds the cap and loads with that cap. *open (Issue #3068)*
- **F19 · #2566 (1728eee0) · `Source/Core/include/Persistence/LocalCacheManager.h:418`** · **userVisible** — The startup/reopen open (OpenStartupCacheOnWorker_, AppController_LocalCacheDb.cpp:330-334) runs the same move-aside rebuild as a repair but passes no QuarantinedTo and never retries with SalvageFrom. **Fix:** Pass QuarantinedTo from the startup/reopen open and retry with SalvageFrom as RepairCacheFileOnWorker_ does. *open (Issue #3060)*
- **F20 · #2547 (1313841d) · `Source/Core/include/Persistence/LocalCacheManager.h:465`** · **userVisible** — stmt() recycles a cached statement with SQLiteCpp's throwing Statement::reset(). sqlite3_reset returns the error of the statement's previous failed step, and exec()/executeStep() do not reset on failure, so after any failed step the next use of that slot throws the OLD error before doing any work. **Fix:** In stmt(), use slot->tryReset() and ignore its result (it only repeats the earlier error), then clearBindings(); add a test that fails one cached write and checks the next one succeeds. *open (Issue #3080)*
- **F21 · #10 (93f561ba) · `Source/Core/src/AppController_LuaBindings.cpp:460`** · **userVisible** — The worker replays the setup scripts before RunAutomationJob installs the instruction-count/shutdown hook, and ReplayActiveSetupScripts installs none. RunLuaSetupChunk_ adds the script to activeSetupScripts_ (lines 742-747) before running it and does not remove it when it is aborted. **Fix:** Install the budget + shutdown hook around ReplayActiveSetupScripts for its two callers (AutomationWorkerLoop, ExecuteLuaMcpTool), and drop a script from activeSetupScripts_ when its main-state run … *open (Issue #3042)*
- **F22 · #172 (51c59e10) · `Source/Core/src/AppController_LuaBindings.cpp:769`** · **userVisible** — The timeout hook only raises a normal Lua error, and pcall is available in the sandbox, so a script can catch the timeout and carry on. The count restarts after each catch, so the instruction limit does not bound execution. **Fix:** Once the budget is spent, make the abort sticky: switch the hook to count 1 so every following instruction errors, and replace pcall/xpcall in the sandbox with wrappers that rethrow the timeout … *open (Issue #3041)*
- **F23 · #144 (7e6762d6) · `Source/Core/src/AppController_LuaBindingsCore.cpp:264`** · **userVisible** — The replacement os table silently differs from standard Lua. os.date does not handle '*t' or a leading '!' (UTC) and passes them to strftime as literal text. The os.time lambda beside it (line 259) takes no parameters, so a date table is ignored and the current time is returned. **Fix:** Implement the table argument for os.time, and '*t' and '!' for os.date, or raise a Lua error for the unsupported forms. *open (Issue #3044)*
- **F24 · #144 (7e6762d6) · `Source/Core/src/AppController_LuaBindingsCore.cpp:272`** · **userVisible** — os.date passes the script's format straight to std::strftime and ignores the localtime_s result. Stock Lua validates the conversion specifiers because the Windows CRT calls the invalid-parameter handler for an unknown one, and that handler terminates the process by default **Fix:** Check the localtime_s/localtime_r result, validate each %-specifier against the C99 list and raise a Lua error for others (as loslib.c checkoption does), and support or reject '!' and '*t'. *open (Issue #3043)*
- **F25 · #1529 (274497e1) · `Source/Core/src/AppController_LuaBindings_Draw.cpp:130`** · **userVisible** — The image-path policy is meant to stop a script causing outbound requests and to allow only local asset paths, but it refuses only http(s). A UNC / '//host/share' path passes, and on Windows ResolveFieldIconAssetPath then runs weakly_canonical on it, on the UI thread, before the allowed-root check. **Fix:** Refuse any path that starts with two slashes or backslashes (including the \\?\UNC\ and \\.\ forms) in LuaImagePathPolicyPure, and do the lexical root check in ResolveFieldIconAssetPath before … *open (Issue #3040)*
- **F26 · #1756 (cc9bbad0) · `Source/Core/src/AppController_LuaBindings_Tickets.cpp:126`** · **userVisible** — The dense-array join is limited by depth (64) only, not by total work. A table that refers to itself twice, or a small shared graph, expands exponentially. maxDump is divided on the way down but never stops the recursion or bounds 'joined'. **Fix:** Carry a shared node budget and an output-size budget by reference, as LuaToJsonImpl does with 'nodes', and stop with an error when either is used up. *open (Issue #3037)*
- **F27 · #1756 (cc9bbad0) · `Source/Core/src/AppController_LuaBindings_Tickets.cpp:171`** · **userVisible** — Any script key that resolves to 'attachments' is taken as local file paths and uploaded to the tracker, with no directory confinement and no confirmation. On a live create the path is uploaded directly, without the staging store's checks. **Fix:** Refuse attachments from Lua and MCP states, or confine them to an allowed directory, or require an on-screen confirmation that names the files. Then correct the two documents. *open (Issue #3039)*
- **F28 · #1756 (cc9bbad0) · `Source/Core/src/AppController_LuaBindings_Tickets.cpp:185`** · **userVisible** — LuaMergeIssueCreateSpec recurses into a nested 'fields' table with no depth or cycle limit, from inside sol2's for_each, without reserving Lua stack. The writes run past the Lua stack's heap block after about nine levels; a cyclic table never stops. The protected call cannot catch either. **Fix:** Pass a depth argument, accept one level (or a small cap) of 'fields', return a preflight error above it, and reserve stack with luaL_checkstack. Add the cyclic-spec case to tests/Lua. *open (Issue #3037)*
- **F29 · #1756 (cc9bbad0) · `Source/Core/src/AppController_LuaBindings_Tickets.cpp:328`** · **userVisible** — create_issue never latches a target. It resolves the focused pane separately for the seed draft (328), the field catalog (336), the offline queue key (353) and the backend (367, inside LaunchIssueCreate_). **Fix:** Latch one PendingActionTarget (pane, backend, cache key) when the job/callback starts, and build the draft, read the catalog, queue and create against that target; return an error if it is retired. *open (Issue #3045)*
- **F30 · #1756 (cc9bbad0) · `Source/Core/src/AppController_LuaBindings_Ui.cpp:171`** · **userVisible** — The imgui.* glues only check g_luaImmediateModeAllowed, which defaults to true, and never check that an ImGui frame is active. The setup script runs on the main state from AppController::Initialize -> InitPlugins -> RunLuaSetupScript, before the first ImGui::NewFrame, when ImGui's CurrentWindow is … **Fix:** In one shared guard used by all imgui.* glues, also raise a Lua error when there is no current context, no frame in progress or no current window *open (Issue #3048)*
- **F31 · #1756 (cc9bbad0) · `Source/Core/src/AppController_LuaBindings_Ui.cpp:432`** · **userVisible** — The registry mirror is skipped when commandRegistry_ is null, and it is always null during the startup run of the setup script: Initialize calls InitPlugins (RunLuaSetupScript("SmatchetHooks.lua"), AppController_Init.cpp:626) before InitCommands, which creates commandRegistry_ (line 690). **Fix:** After RegisterBuiltinCommands in InitCommands, mirror every entry of luaGlobalActions_ through a helper shared with LuaUiRegisterGlobalActionBind. *open (Issue #3047)*
- **F32 · #1756 (cc9bbad0) · `Source/Core/src/AppController_LuaBindings_Ui.cpp:449`** · **userVisible** — The registry mirror of a Lua global action never runs the action. The handler passes the callback function name (cbName) to ExecuteLuaGlobalAction, but that function (AppController_LuaBindings_Draw.cpp:1333) looks the entry up by action name (pair.first == name). **Fix:** Capture the action name and call ExecuteLuaGlobalAction(name); this also picks up a callback replaced later under the same name. *open (Issue #3046)*
- **F33 · #100 (3e5c0669) · `Source/Core/src/Commands/Builtin/BuiltinCommands_Config.cpp:94`** · **userVisible** — config.reload never re-reads the file. The handler only calls ConfigManager::Load(), and LoadImpl (ConfigManager_Load.cpp:1382) returns the cached config whenever GetHasCachedConfigRef() is true, which it is after the first Load at boot. **Fix:** Call ConfigManager::InvalidateCache() before Load(), then post the reloaded values of the Live keys into LiveConfig on the UI thread (Restart keys keep their running value), so the next UI save does … *open (Issue #3070)*
- **F34 · #680 (b8de96dc) · `Source/Core/src/Config/ConfigManager.cpp:206`** · **userVisible** — The table saves fields that Load has already overwritten from the environment. The note above the table keeps db_path out because saving it would break 'overrides take effect this process only', but tracker_type, domain, plane_url, github_base_url, linear_base_url, log_min_level, mcp_port, … **Fix:** Record which keys were overridden and their file values at Load. In ImageToJsonLocked, write the file value back for a key whose image value still equals the override. *open (Issue #3073)*
- **F35 · #680 (b8de96dc) · `Source/Core/src/Config/ConfigManager.cpp:265`** · **userVisible** — The move to field tables dropped the load of show_lua_automation_window. Before this PR, Load read it (j.value("show_lua_automation_window", cfg.ShowLuaAutomationWindow)); the diff of b8de96dc8 removes that line and re-adds only the save. **Fix:** Add {"show_lua_automation_window", &TrackerConfig::ShowLuaAutomationWindow} to kBoolFields, drop the explicit save line, and add a round-trip test. *open (Issue #3072)*
- **F36 · #962 (472c2de3) · `Source/Core/src/Config/ConfigManager_Panes.cpp:115`** · **userVisible** — j.dump(4) uses the strict UTF-8 handler and throws nlohmann type_error.316 on a pane title that is not valid UTF-8. Nothing validates the title: pane.rename stores args['title'] as given, and LuaToJson copies Lua bytes unchecked. SavePanesToDisk has no try/catch and is called from the UI frame **Fix:** Dump with error_handler_t::replace (or catch and log inside SavePanesToDisk), and reject or repair invalid UTF-8 in pane.rename. *open (Issue #3074)*
- **F37 · #97 (4e7e0d42) · `Source/Core/src/Config/ConfigManager_PathUtils.cpp:568`** · **userVisible** — The storage-mode marker is checked through FileExists (path decoded as UTF-8, wide API) but read and written with narrow std::ifstream/std::ofstream (lines 568 and 603), which MSVC decodes with the ANSI code page. For a non-ASCII directory the two can never agree on one file. **Fix:** Write with AtomicWriteTextFile, read through a wide / u8path stream, and give the bootstrap a UTF-8 exe directory in the same change. *open (Issue #3079)*
- **F38 · #1453 (809b3053) · `Source/Core/src/Config/ConfigManager_Views.cpp:270`** · **userVisible** — A backend's first default view takes its query from cfg.JqlQuery, but that field holds the active view's query of whichever tracker was in use before. On a tracker switch the new backend's default view is therefore created and saved with the other tracker's query. **Fix:** Seed from cfg.JqlQuery only when it belongs to this backend (first run, no other bucket in the file); otherwise use the backend's own default query. *open (Issue #3077)*
- **F39 · #97 (4e7e0d42) · `Source/Core/src/Config/ConfigManager_Views.cpp:452`** · **userVisible** — `j.dump(4)` uses nlohmann's strict error handler, so one invalid UTF-8 byte in any view's name, query or column key throws. The config-save worker catches the throw in DrainSlot, logs it and drops the whole snapshot. **Fix:** Dump with nlohmann::json::error_handler_t::replace (as PendingActionPolicyPure and FieldOptionsJsonPure do), or reject/repair invalid UTF-8 when a view is created or updated. *open (Issue #3075)*
- **F40 · #97 (4e7e0d42) · `Source/Core/src/Config/ConfigManager_Views.cpp:497`** · **userVisible** — SavePersistentViewsToDisk takes the IO mutex and file lock for the write only, and LoadPersistentViewsFromDisk takes them for the read only. **Fix:** Add a views read-modify-write mutex and hold it across load, change and save in all three places, for example through one ConfigManager::UpdatePersistentViews(mutate) entry point. *open (Issue #3076)*
- **F41 · #2547 (1313841d) · `Source/Core/src/Persistence/LocalCacheLocationMigration.cpp:95`** · **userVisible** — Any stat failure is reported as Missing, not just 'not found'. With no other candidate AnyExists stays false and the empty target is created, which ends all later imports. ProbeLegacyCandidate deliberately treats permission and I/O faults as Busy to avoid this. **Fix:** Return Missing only when status.type() is not_found. Treat any other error as an existing but unreadable (Busy or Deferred) candidate, so that no empty target is created. *open (Issue #3065)*
- **F42 · #2547 (1313841d) · `Source/Core/src/Persistence/LocalCacheLocationMigration.cpp:598`** · **userVisible** — The copy loop imports the first readable candidate without looking at probes.Busy. A file that is only locked is considered only when no readable one could be used, although its queue size is unknown and publishing the target ends every later import. **Fix:** When a busy candidate exists and the best readable one has no live queue rows, do not publish: borrow the busy file or return Deferred so the next start decides with full information. *open (Issue #3064)*
- **F43 · #2547 (1313841d) · `Source/Core/src/Persistence/LocalCacheLocationMigration.cpp:619`** · **userVisible** — UseLegacyThisSession gives this process the legacy file for its whole session but releases the init-lock on return and leaves no marker that the file is borrowed. A second process can then import that file and publish the target while the first is still writing to it. **Fix:** Hold a lock or lease for the lifetime of a borrowed session (for example a <target>.borrowed file with an OS lock that ImportLegacyLocalCacheIfNeeded checks and answers with Deferred), or make the … *open (Issue #3063)*
- **F44 · #2547 (1313841d) · `Source/Core/src/Persistence/LocalCacheLocationMigration.cpp:621`** · **userVisible** — The import publishes a complete WAL-mode database at `target` without checking for a leftover `<target>-wal` or `<target>-journal`. Only the main file's existence is tested (704, 745). **Fix:** Under the init-lock, after re-checking that the target is absent and before Publish, move aside or remove `<target>-wal`, `-shm` and `-journal`. Refuse to publish (Deferred) if they cannot be moved. *open (Issue #3067)*
- **F45 · #2547 (1313841d) · `Source/Core/src/Persistence/LocalCacheLocationMigration.cpp:690`** · **userVisible** — Every non-corruption probe error sets Busy, including permanent ones such as SQLITE_CANTOPEN from permissions or from a WAL-mode file in a read-only directory. If no candidate is readable, the import always answers UseLegacyThisSession for that file (589-591 and 560-564). **Fix:** Separate lock codes (IsTransientBusyCode) from permanent access errors. For a permanent error, do not borrow a file that cannot be opened for writing: retry the read-only open with immutable=1 when … *open (Issue #3066)*
- **F46 · #2547 (1313841d) · `Source/Core/src/Persistence/LocalCacheManager_CacheIdentity.cpp:79`** · **userVisible** — After a Repair, StampRebuiltCacheMigrations calls the re-key with an empty list, which only sets the once-only flag. Queue rows salvaged from a file that was never re-keyed keep their legacy kind key for good and are never replayed. **Fix:** Pass cache_keys::LegacyCacheKeyRekeys(config) into the repair's stamp step (captured before the worker starts) and add a repair test with a legacy-keyed queue row. *open (Issue #3062)*
- **F47 · #2547 (1313841d) · `Source/Core/src/Persistence/LocalCacheManager_Salvage.cpp:184`** · **userVisible** — The bulk copy uses INSERT OR IGNORE and treats any statement that does not throw as a complete table. OR IGNORE also silently skips rows that violate NOT NULL or the primary key, which is what damaged records look like: a zeroed cell decodes as all-NULL columns. **Fix:** Return false from CopyTable when fewer rows were inserted than the source SELECT yields, and set complete=false in CopyRowsOneByOne when exec() returns 0. *open (Issue #3061)*
- **F48 · #2583 (08e6ac73) · `Source/Core/src/Persistence/LocalCacheManager_Tickets.cpp:480`** · **userVisible** — SaveTicketKeepingSyncMeta replaces the whole shared cache row with one pane's in-memory copy and leaves ticket_sync_meta as it was, without checking that the copy has the stored version or the stored field set. **Fix:** Inside the transaction read the stored meta and row. Same version: write the merge of both, honouring a deliberately removed comment-thread rich key (MergeSameVersionRow alone would bring it back). *open (Issue #3069)*
- **F49 · #1225 (b251c1b2) · `Source/Core/src/Persistence/SmatchetImageTextureCache.cpp:206`** · **userVisible** — The pre-decode guard checks only the header dimensions, so a PNG whose compressed IDAT inflates far beyond its declared size still forces a huge allocation. **Fix:** For PNG input, collect the IDAT data and inflate it first into a fixed buffer with stbi_zlib_decode_buffer (it does not grow), sized from the IHDR (scanlines plus filter bytes, with interlace slack) *open (Issue #3059)*
- **F50 · #8 (42e5d917) · `Source/Plugins/LuaConsole/LuaConsolePlugin.cpp:174`** · **userVisible** — The disk-full check tests o.good() right after operator<<, before the stream is flushed or closed. A script smaller than the stream buffer is still only in memory then, so good() is true; the real write fails in the ofstream destructor, which ignores it. **Fix:** Use ConfigManager::AtomicWriteTextFile (temp + rename), as LuaScriptLibraryService::SaveAutomationScriptContent does; run it on the worker that fixes a related finding. *open (Issue #3050)*
- **F51 · #2087 (08327385) · `Source/Plugins/LuaConsole/LuaConsolePlugin.cpp:278`** · **userVisible** — The provenance check has no way back when the selection moves behind a dirty buffer. If the tracked name is missing from one directory scan, SyncSelectionToList clears selectedScriptName_ and the next scan auto-selects the first list entry. **Fix:** In SyncSelectionToList keep the selection while the buffer is dirty and editorContentName_ equals it, or restore the selection without a reload when the user picks editorContentName_ again. *open (Issue #3052)*
- **F52 · #2087 (08327385) · `Source/Plugins/LuaConsole/LuaConsolePlugin.cpp:421`** · **userVisible** — The 'known on disk' test looks in scriptList_, but RefreshScriptList always adds Automation.lua, SmatchetHooks.lua and RunLua.lua to that list even when they do not exist (kEnsure). A missing file with one of those names is therefore classed as ReadFailed, not NotFound. **Fix:** Keep the enumerated names separate from the synthetic ones and test only the enumerated set, or have the worker report absent versus unopenable (errno ENOENT / GetLastError). *open (Issue #3051)*
- **F53 · #141 (cfab5997) · `Source/Plugins/Mcp/McpJsonRpcPure.cpp:97`** · **userVisible** — TruncateOneLine cuts at a raw byte offset and can leave half a UTF-8 character. Its output is later serialized with nlohmann's strict dump(), which throws type_error.316: in the resources/read error message, and in the MCP activity log that debug.mcp_status returns. **Fix:** Make TruncateOneLine delegate to TruncateUtf8WithEllipsis (StringUtil.h:47, already included by this TU). Replace the cr.Error.Message.substr(0, 80) cut at McpPlugin.cpp:626 the same way. *open (Issue #3058)*
- **F54 · #8 (42e5d917) · `Source/Plugins/Mcp/McpPlugin.cpp:189`** · **userVisible** — NeedsRestart compares only settings and ignores that the server is not running, although the status it reads carries ServerRunning. port_ and bind_host are set even when bind_to_port failed, so a dead server looks up to date and SyncMcpPluginWithConfig does nothing. **Fix:** Record a bind/listen failure in Impl and return true from NeedsRestart when it is set (a plain !ServerRunning test would also fire during normal start-up). *open (Issue #3056)*
- **F55 · #48 (d7c94e1e) · `Source/Plugins/Mcp/McpPlugin.cpp:343`** · **userVisible** — OnStart overwrites the shared <userData>/instance.json before the server has bound its port, and OnStop deletes the file without checking that it still describes this process. **Fix:** Write the file only after bind_to_port succeeds, and on stop remove it only when its pid is this process. *open (Issue #3055)*
- **F56 · #8 (42e5d917) · `Source/Plugins/Mcp/McpPlugin.cpp:452`** · **userVisible** — NeedsRestart does not compare the tracker domain (or McpExportFields), yet OnStart caches both. HandleAttachmentProxy checks the URL against the cached impl_->tracker_domain but attaches the credentials of a fresh ConfigManager::Load(). **Fix:** In HandleAttachmentProxy derive the allowed domain from the same currentCfg that supplies the credentials (NormalizeDomain(currentCfg.Domain)). *fixed (#2858)*
- **F57 · #635 (5a85fef3) · `Source/Plugins/Mcp/McpPlugin.cpp:838`** · **userVisible** — The SSE stream only ever sends the endpoint event and heartbeats. JSON-RPC responses go into the POST body of /mcp/messages (line 1125) and never onto the stream. **Fix:** Give each SSE stream a session id in the endpoint URL and queue responses for POSTs with that id to the stream (answer the POST with 202). *open (Issue #3057)*
- **F58 · #635 (5a85fef3) · `Source/Plugins/Mcp/McpPlugin.cpp:975`** · **userVisible** — The JSON-RPC Lua tool branch treats an empty result with no error as an unknown tool and answers -32601 'Method not found'. ExecuteLuaMcpTool always sets outError for an unknown or unavailable tool, so this branch is reached only after the tool ran successfully and returned an empty string. **Fix:** Decide on error.empty() alone: return result (even when empty) as success, otherwise the error. *open (Issue #3054)*
- **F59 · #12 (02fe09e5) · `Source/Plugins/Mcp/McpPlugin.cpp:1224`** · **userVisible** — shuttingDown is set but the listen thread never reads it. In cpp-httplib v0.61 stop() is a no-op while svr_sock_ is still INVALID_SOCKET (it even clears is_decommissioned). An OnStop that runs before the new thread reaches bind_to_port therefore stops nothing **Fix:** In the listen thread, check shuttingDown after bind_to_port succeeds and before listen_after_bind, and return if set. OnStop already sets the flag before stop(), so either order then terminates. *open (Issue #3053)*

### LOW (63), indexed by file

59 are `userVisible`, marked UV; they stay in this ledger and were not filed as Issues.

- `Source/Core/include/AiLuaPromptRateLimit.h` — #1221:47 (F60, UV)
- `Source/Core/include/Config/ConfigManager.h` — #157:500 (F61), #1909:925 (F62, UV), #64:931 (F63, UV)
- `Source/Core/include/LuaScriptConsent.h` — #1840:134 (F64, UV)
- `Source/Core/include/Persistence/LocalCacheManager.h` — #2566:82 (F65, UV), #2566:84 (F66, UV), #334:344 (F67, UV)
- `Source/Core/include/Persistence/LocalCacheStatusPure.h` — #2547:64 (F68, UV)
- `Source/Core/include/Persistence/SrvHeapBudgetPure.h` — #2546:18 (F69, UV)
- `Source/Core/src/AppController_LuaBindings.cpp` — #1439:312 (F70, UV), #1840:405 (F71, UV), #1271:474 (F72, UV)
- `Source/Core/src/AppController_LuaBindingsCore.cpp` — #1246:223 (F73, UV)
- `Source/Core/src/AppController_LuaBindings_Ai.cpp` — #1756:168 (F74, UV)
- `Source/Core/src/AppController_LuaBindings_Draw.cpp` — #1529:130 (F75, UV), #1840:1151 (F76, UV)
- `Source/Core/src/AppController_LuaBindings_Tickets.cpp` — #1756:77 (F77, UV), #1756:80 (F78, UV), #1756:124 (F79, UV), #1756:134 (F80, UV), #1756:304 (F81, UV)
- `Source/Core/src/AppController_McpActivity.cpp` — #1660:3 (F82)
- `Source/Core/src/Commands/Builtin/BuiltinCommands_Config.cpp` — #100:79 (F83, UV)
- `Source/Core/src/Config/ConfigManager_Load.cpp` — #1840:945 (F84, UV), #1952:1197 (F85, UV)
- `Source/Core/src/Config/ConfigManager_Panes.cpp` — #962:81 (F86, UV)
- `Source/Core/src/Config/ConfigManager_PathUtils.cpp` — #97:165 (F87, UV), #97:639 (F88, UV), #97:922 (F89, UV)
- `Source/Core/src/Config/ConfigManager_Save.cpp` — #2672:670 (F90, UV)
- `Source/Core/src/Config/ConfigManager_Views.cpp` — #2672:457 (F91, UV), #97:473 (F92, UV)
- `Source/Core/src/ConfigSaveWorker.cpp` — #2085:257 (F93, UV)
- `Source/Core/src/Persistence/LocalCacheLocationMigration.cpp` — #2547:285 (F94, UV), #2547:314 (F95, UV), #2547:348 (F96), #2547:736 (F97, UV)
- `Source/Core/src/Persistence/LocalCacheManager.cpp` — #2566:41 (F98), #2547:218 (F99, UV), #2584:388 (F100, UV), #334:767 (F101, UV)
- `Source/Core/src/Persistence/LocalCacheManagerInternal.h` — #2547:143 (F102, UV)
- `Source/Core/src/Persistence/LocalCacheManager_CacheIdentity.cpp` — #2547:68 (F103, UV)
- `Source/Core/src/Persistence/LocalCacheManager_Retention.cpp` — #2565:42 (F104, UV)
- `Source/Core/src/Persistence/LocalCacheManager_Salvage.cpp` — #2547:142 (F105, UV), #2547:393 (F106, UV)
- `Source/Core/src/Persistence/LocalCacheManager_Tickets.cpp` — #2583:469 (F107, UV)
- `Source/Core/src/Persistence/SmatchetImageTextureCache.cpp` — #1225:207 (F108, UV)
- `Source/Plugins/LuaConsole/LuaConsolePlugin.cpp` — #1928:380 (F109, UV), #1928:436 (F110, UV), #2192:672 (F111, UV), #2440:1167 (F112, UV)
- `Source/Plugins/Mcp/McpJsonRpcPure.cpp` — #141:64 (F113, UV), #141:93 (F114, UV), #141:116 (F115, UV), #141:337 (F116, UV)
- `Source/Plugins/Mcp/McpPlugin.cpp` — #48:343 (F117, UV), #1686:608 (F118, UV), #1235:807 (F119, UV), #635:1078 (F120, UV), #635:1119 (F121, UV)
- `Source/Plugins/Mcp/McpPlugin.h` — #1893:127 (F122, UV)

## Batch 35 — Pass B part 2: sync, offline queue, grid edits and the local database (22 chunks, 2026-12-23) — 0 fixed elsewhere, 92 open

**This is a second look, not a new range. The frontier line in Batch 33 stays as it is.** Pass B reviews the surviving lines of every PR up to #2676 that CodeRabbit did not review, or reviewed only in part, ordered by risk.

Coverage: **13,648 surviving lines from 139 PRs in 22 chunks; 22 returned, 0 missing.** A PR can have more lines in later parts, so no PR is declared clean here. Net: **3 CRITICAL, 7 HIGH, 38 MEDIUM, 44 LOW** (92 findings, 87 `userVisible`). 44 Issues cover the defects at MEDIUM and above that are not already tracked.

**Method.** As in Batch 33, at the same baseline (develop `bd670e901`). Each chunk got two independent reviews by a top model at high effort (correctness; runtime and threading), then an adversarial check of every finding, then two skeptics on each CRITICAL and HIGH. The skeptics lowered two findings to MEDIUM. The code behind each CRITICAL and HIGH was read again before its Issue was filed. Nothing was built or run, except small test programs where a finding says so.

**Headlines.** Queued offline writes use up all their attempts about three minutes into an outage and are not sent on reconnect (#2977). Reopening a description shows the text from before the last save, and saving again brings it back (#2978). A conflict resolved while another tracker is on screen stores a wrong value (#2979). A pane hidden for 30 seconds is empty when shown again, for the whole outage when offline (#2980). A Time remaining typed in Log work is ignored unless Enter is pressed (#2981). A new issue does not appear in the grid (#2982), and Bulk Import repeats its requests while it is open (#2983). The CRITICAL rows are database or settings work on the UI thread (#2984 to #2986): the project checklist fixes that severity, but the stall needs another task to hold the database, so the Issues are P2.

**Already known, confirmed again and not counted:** a second quick Ctrl+Z or Ctrl+Y on one cell loses an undo step (#2893); characters typed just after type-to-edit starts are dropped (fix in open PR #2824).

### Actionable set — CRITICAL, HIGH and MEDIUM (48)

Shortened. The full text of all 92 is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl) (`batch: batch-35`).

**CRITICAL (3)**

- **F1 · #100 (3e5c0669) · `Source/Core/src/Commands/Builtin/BuiltinCommands_Offline.cpp:38`** · **userVisible** — The offline.* handlers read and write SQLite inline on whatever thread dispatches them, and the Command Palette (CommandPaletteUi::drainPendingDispatch), main menu, toolbar and Unreal console queue all dispatch on the UI thread. **Fix:** Run the handler bodies on a worker when the dispatch source has a frame loop (the pattern #2583 used for ticket.create: return at once and report through a toast or deferred result), or answer … *open (Issue #2985)*
- **F2 · #2539 (4569545b) · `Source/Core/src/Persistence/EditMetaCacheService.cpp:776`** · **userVisible** — WarmIssueEditMetaAsync loads the configuration on the UI thread from the grid render loop; after any config save the load reads and parses the config files and can wait up to 2 s for the save window. **Fix:** Do not call ConfigManager::Load() before the launch. Either load the config as the first statement of the launched task, or pass a null configSnapshot so LoadIssueEditMeta loads it on the worker … *open (Issue #2986)*
- **F3 · #2547 (1313841d) · `Source/Core/src/Persistence/LocalCacheManager_PendingQueues.cpp:205`** · **userVisible** — The Offline Queue panel's dead-letter restore and delete for creates and field edits run their SQLite writes synchronously on the UI thread, once per selected row: a ConnGuard wait behind any worker holding the single connection, then a RunTxn_ transaction with sleep_for retries (restore) or a … **Fix:** Run the panel's restore and delete for creates and field edits on a worker and post the summary (and the status line) back to the UI thread, as PendingActionQueueService::RestoreDead / DeleteDead do … *open (Issue #2984)*

**HIGH (7)**

- **F4 · #2075 (58f1f83c) · `Source/Core/include/Sync/PaneOwnedTicketIdStore.h:136`** · **userVisible** — A pane hidden behind another tab for 30 s is retired and its owned-id set becomes an empty tombstone. When the user comes back to it, the cache seed reads nothing, so the grid is empty until a full sync completes with rows **Fix:** Keep the retired pane's last id set readable for the seed and refresh without letting it pin rows (a non-retaining slot in the entry, or the set ForgetPaneOwnedTicketIds already moves into … *open (Issue #2980)*
- **F5 · #2565 (13bee612) · `Source/Core/src/AppController_CatalogAndFieldEdit.cpp:494`** · **userVisible** — A successful prefetch saves the fetched rows to the cache and then runs a wholesale refresh that reads only the pane's recorded owned ids, so the rows never enter a synced pane's roster **Fix:** Admit the saved ids to the pane the prefetch was latched for (AddPaneOwnedTicketId per saved row before the refresh, or an admit list on the roster read) and refresh that pane instead of … *open (Issue #2983)*
- **F6 · #2565 (13bee612) · `Source/Core/src/AppController_CatalogAndFieldEdit.cpp:722`** · **userVisible** — A just-created issue is saved to the cache but never added to the pane's owned set, so the post-create refresh (owned ids only) leaves it out of the grid. Severity raised from MEDIUM: it needs no special state, every pane that completed one sync has a recorded set, including the default pane. **Fix:** Before the refresh, record the created id for the pane the create was latched to (AddPaneOwnedTicketId(cacheBackendKey, paneId, result.IssueKey)), or route the seeded ticket through … *open (Issue #2982)*
- **F7 · #2380 (b428b5d8) · `Source/Core/src/ConnectivityMonitorService.cpp:140`** · **userVisible** — Each down probe holds offline replay for a fixed 25 s (Source/Core/src/ConnectivityMonitorService.cpp:25, 84-85, 129-131) while #2380 spaces down probes 20/40/80/120 s apart (:139-147, ConnectivityProbeSchedule.h:21-27). **Fix:** Gate TickOfflineCreates / TickOfflineFieldEdits / PendingActionQueueService::Tick on the connectivity state (skip while TransportDown or ServiceUnavailable *open (Issue #2977)*
- **F8 · #1469 (d849b142) · `Source/Core/src/FieldEditPipelineService.cpp:551`** · **userVisible** — ApplyFieldEditResult updates only the display value of an edited rich-text field; the row keeps the pre-edit ADF / HTML in fieldRichValues, which the long-text editor seed, the cell tooltip and the next edit's conflict base read in preference to the display value. **Fix:** Carry the rich payload the pipeline built in FieldEditResult and store it in updatedTicket.fieldRichValues, or at least erase fieldRichValues[fieldId] for each key of UpdatedDisplayValues so the … *open (Issue #2978)*
- **F9 · #1072 (8429ca78) · `Source/Core/src/Sync/OfflineQueueService.cpp:730`** · **userVisible** — ResolveFieldEditConflict rebuilds a suspended row's payload from the focused pane's field catalog and payload builder, never from the tracker named by row.BackendKey. With another tracker focused the field is missing and the bare display string is stored **Fix:** Resolve against the row's own backend: find the live context whose cache key equals row.BackendKey and use its catalog and Mutations *open (Issue #2979)*
- **F10 · #2441 (3d1ff166) · `Source/Core/src/TicketFieldEditor_Worklog.cpp:458`** · **userVisible** — A Time remaining typed in Log work and left with Tab or a click (no Enter in that field) leaves TimeRemainingManuallyEdited false. Save then checks an empty string instead of the typed text and sends adjustEstimate=auto, so the typed remaining estimate is neither validated nor sent **Fix:** Set the flag from the text, not from Enter: when the Time remaining input deactivates after an edit (IsItemDeactivatedAfterEdit fires in the probe) or its buffer differs from the last value the … *open (Issue #2981)*

**MEDIUM (38)**

- **F11 · #2547 (1313841d) · `Source/Core/include/Persistence/LocalCacheDbPathPure.h:109`** · **userVisible** — The planner decodes every base directory as UTF-8 (`fs::u8path(*base)` here, `fs::u8path(*bases[i])` at line 119), but on Windows the directories its only caller passes (AppController_Init.cpp:287-293) are ANSI-code-page bytes: `GetPlatformSharedUserDataDirectory` reads … **Fix:** Give the planner UTF-8 inputs: read LOCALAPPDATA/APPDATA with GetEnvironmentVariableW and the exe path with GetModuleFileNameW and convert to UTF-8 (or convert the three ConfigManager directories … *open (Issue #3020)*
- **F12 · #2547 (1313841d) · `Source/Core/include/Persistence/LocalCacheLocationMigration.h:31`** · **userVisible** — When every legacy file is corrupt an empty target is created, the import never runs again and the legacy file's queued writes are neither salvaged nor replayed. A file corrupt at probe time is not reported to the user at all **Fix:** Run the existing queue salvage (attach a working copy, copy kSalvageTables) from the corrupt legacy file into the fresh target *open (Issue #3019)*
- **F13 · #2547 (1313841d) · `Source/Core/include/Persistence/LocalCacheLocationMigration.h:80`** · **userVisible** — The one-time import is guarded only by 'target does not exist' (LocalCacheLocationMigration.cpp:704 PathExists(target)); the legacy file is never written or marked and nothing else records that it was imported, while the copy carries its pending_creates / pending_field_edits / pending_actions rows … **Fix:** Record the import outside the legacy file (a marker in the user-data directory naming the imported file and surviving deletion of the target) and skip the import when it is present *open (Issue #3018)*
- **F14 · #2075 (58f1f83c) · `Source/Core/include/Sync/PaneOwnedTicketIdStore.h:15`** · **userVisible** — A wholesale local-data refresh on a revived (tombstoned) pane whose first sync is still streaming, or ended partial, replaces the roster with nothing (or only the admitted row). **Fix:** Do not let a wholesale refresh replace the roster of a pane whose set is a tombstone awaiting its first publish (skip the replace or merge only the admitted row), or give 'revived, first sync … *open (Issue #2987)*
- **F15 · #2024 (964a05d8) · `Source/Core/include/Sync/TicketSyncService.h:383`** · **userVisible** — A pane's stale sweep deletes rows a sibling pane's in-flight sync has saved but not yet merged: the retained set only sees the sibling's roster and its recorded owned ids. **Fix:** Add each sibling's in-flight session ids (PendingBatches row ids plus KeepIds, or a worker-side saved-this-session set) to the retained set, or defer the stale delete while a sibling context on the … *open (Issue #3005)*
- **F16 · #2024 (964a05d8) · `Source/Core/include/Sync/TicketSyncService.h:398`** · **userVisible** — A trusted zero-row full sync never removes from the pane's roster (or its owned-id set) a row a sibling pane retains. **Fix:** When the empty result is trusted (the guard did not skip), converge the roster to the empty keep set and publish the empty owned-id set. Add a test with a sibling-retained row. *open (Issue #3006)*
- **F17 · #2296 (17db0fe2) · `Source/Core/src/AppController_CatalogAndFieldEdit.cpp:418`** · **userVisible** — The worker's catalog apply move-assigns AvailableComponents / AvailableIssueTypeMeta and clears the error and warning strings under availableFieldsMutex_, while the UI thread reads the same members through reference accessors that take no lock: a data race, and a use-after-free when the UI is … **Fix:** Publish issue-type meta, components and the banner strings the way AvailableFields is published (shared_ptr<const ...> swapped under the mutex, accessors returning the handle or a copy taken under … *open (Issue #2988)*
- **F18 · #2565 (13bee612) · `Source/Core/src/AppController_CatalogAndFieldEdit.cpp:494`** · **userVisible** — A wholesale refresh that lands while a streaming sync is applying replaces the roster with the rows of the owned set recorded by the previous session, dropping rows this session added **Fix:** Add each streamed id to the pane's owned set as its batch is applied (also covers incomplete sessions), or merge by id / defer the wholesale replace while the pane's session is active. *open (Issue #2987)*
- **F19 · #1138 (49932ed8) · `Source/Core/src/AppController_CatalogAndFieldEdit.cpp:1841`** · **userVisible** — FetchPaneGroupMembers answers from GridLiveContext::groupRoster.MembersByGroup, keyed by group name only, before it even looks at the backend, and nothing ever clears that map: the only references to groupRoster / MembersByGroup in the tree are in this function (cache hit at 1841-1846, write-back … **Fix:** Scope the roster to the backend: clear groupRoster (under rosterMutex_) wherever the context's Backend is swapped, or key it by backend generation / cache backend key and compare on the hit *open (Issue #2990)*
- **F20 · #1472 (b58b1a11) · `Source/Core/src/AppController_Connectivity.cpp:82`** · **userVisible** — GetLastTicketSyncWarning returns a reference to ConnectivityMonitorService::lastTicketSyncWarning_, a plain std::string with no mutex that the UI thread assigns and clears (ConnectivityMonitorService.cpp:124, 237, 395; SetLastTicketSyncWarning via GridContextDepsAdapter.cpp:275 **Fix:** Do not hand out a reference across threads: guard lastTicketSyncWarning_ with a mutex and return a copy for non-UI readers (keep a UI-only reference accessor if the per-frame cost matters), or make … *open (Issue #2991)*
- **F21 · #2547 (1313841d) · `Source/Core/src/AppController_LocalCacheDb.cpp:502`** · **userVisible** — A 'Retry opening' that fails again replaces the session's populated memory-only cache with a new empty one and re-reads every pane from it, so all grids go empty and no sync is started. **Fix:** On isReopen && !outcome.Opened keep the published cache: do not create or publish a new ':memory:' cache, skip ResetForCacheRecreate and the pane re-reads, only update LastError and lower the gate … *open (Issue #3009)*
- **F22 · #2547 (1313841d) · `Source/Core/src/AppController_LocalCacheDb.cpp:608`** · **userVisible** — StartReopenLocalCache calls ConfigManager::Load() on the UI thread from an ImGui button handler; with a cold config cache that is a synchronous settings-file read plus secret-store read in the render frame. **Fix:** Read nothing config-derived on the UI thread: compute Rekeys and the tracker-type fallback on the open worker (a flag in StartupCacheOpenRequest), as RunCacheRetentionSweepOnWorker_ now does. *open (Issue #2986)*
- **F23 · #2583 (08e6ac73) · `Source/Core/src/AppController_LocalCacheRebuild.cpp:512`** · **userVisible** — A repair that fails before moving the file replaces the cache object with a fresh one on the same damaged file, which clears the corruption latch although nothing was repaired. **Fix:** Carry the damage to the reopened object (an OpenOptions flag or a mark call on the fallback cache) or keep a controller-level 'repair still owed' flag that GetLocalCacheStatus ORs into … *open (Issue #3011)*
- **F24 · #2583 (08e6ac73) · `Source/Core/src/AppController_LocalCacheRebuild.cpp:561`** · **userVisible** — The rebuild worker joins the whole background task pool, unbounded, while the cache is already withdrawn, so a long task that never touches the cache holds the app without a local cache for its whole duration. **Fix:** Do not join the whole pool here: rely on the bounded use_count wait in ReleaseWithdrawnCache_ (it restores the cache and reports 'still in use'), or bound the join with the same budget and the abort … *open (Issue #3012)*
- **F25 · #2583 (08e6ac73) · `Source/Core/src/AppController_LocalCacheRebuild.cpp:566`** · **userVisible** — A Repair that has passed the UI-thread withdraw still moves the database aside after shutdown raised cacheRecreateAbort_, and the same flag makes the salvage copy nothing. **Fix:** Check cacheRecreateAbort_/shuttingDown_ before RepairCacheFileOnWorker_ and put the old file back in use untouched *open (Issue #3010)*
- **F26 · #100 (3e5c0669) · `Source/Core/src/Commands/Builtin/BuiltinCommands_Offline.cpp:77`** · **userVisible** — offline.replay_now only runs the per-frame ticks, never restarts the replay timers, and reports triggered:true whether or not a pass started. **Fix:** Add a retry-now entry to IAppOfflineQueue that reuses RetryOfflineQueuesNow (snapshot refresh + RestartReplayTimersNow + ticks, pending actions included) and return what happened (started, or skipped … *open (Issue #2989)*
- **F27 · #2546 (1511cb5b) · `Source/Core/src/Config/CacheBackendKeyPure.cpp:122`** · **userVisible** — For a configured Jira site other than the active one, JiraSiteCacheKey hashes the active site's email, so when the two sites use different emails the key names a namespace that site's sync never wrote under. The link-gesture project lookup reads that key for every non-active site. **Fix:** Use cfg.Email only when `domain` normalizes to LiveJiraDomain(cfg); otherwise use that instance's Email, else JiraBackends[0].Email. *open (Issue #3014)*
- **F28 · #1472 (b58b1a11) · `Source/Core/src/ConnectivityMonitorService.cpp:110`** · **userVisible** — A retryable sync failure marks the tracker TransportDown and forces a probe; when the probe endpoint is healthy the probe result arms the recovery latch, and the UI answers recovery with an immediate resync plus catalog refetch. **Fix:** Do not arm the recovery resync when the degraded state was written by a failed fetch and not by a failed probe, or back off recovery-triggered resyncs (exponential, capped) after one fails again. *open (Issue #2992)*
- **F29 · #2380 (b428b5d8) · `Source/Core/src/ConnectivityMonitorService.cpp:188`** · **userVisible** — While the app is background-idle the gate at Source/Core/src/ConnectivityMonitorService.cpp:188 launches no scheduled probe, so no down-probe result re-issues the 25 s replay hold (:129-131), while the offline replay ticks keep running every frame with no idle or connectivity gate. **Fix:** Skip the replay ticks while the last state is TransportDown/ServiceUnavailable (recovery already calls RestartReplayTimers), or keep the timers pushed while paused for idle in a down state. *open (Issue #2977)*
- **F30 · #2439 (673a37ee) · `Source/Core/src/DraftStore.cpp:118`** · **userVisible** — LoadOnWorker does not tell 'file absent' from 'file present but not read'. When ReadDraftFile returns false for an existing file (fs::exists/file_size error :92-97, open failure :105-108, zero bytes read :112) the map stays empty, loaded is set and the worker stays armed, so the first draft change … **Fix:** Have ReadDraftFile return absent / unreadable / read. On unreadable, retry the load before the first write, or move the existing file aside (smatchet_drafts.json.unread-<ts>) before the first save, … *open (Issue #3016)*
- **F31 · #2439 (673a37ee) · `Source/Core/src/DraftStore.cpp:133`** · **userVisible** — The draft store loads smatchet_drafts.json once at Start and every later save replaces the whole file with this process's in-memory map, with no cross-process lock and no re-read/merge. **Fix:** Make the save a read-merge-write on the worker under smatchet::fileio::ScopedFileLock: re-read the file, merge per key with the newer UpdatedUnixMs winning, and keep tombstones for keys erased in … *open (Issue #3015)*
- **F32 · #2546 (1511cb5b) · `Source/Core/src/Persistence/AttachmentDiskCache.cpp:197`** · **userVisible** — An attachment whose stored name is exactly entry.json shares its path with the entry's metadata file: Store writes the bytes, then replaces them with the metadata JSON, returns Ok with that path, and every later Lookup is a hit on the metadata file. **Fix:** Reserve the metadata name: in StoredFileName or Store, rename a stored name equal to kEntryMetaFileName (case-insensitive) to e.g. *open (Issue #3013)*
- **F33 · #2536 (fe9e56e5) · `Source/Core/src/Persistence/IssueTransitionsCacheService.cpp:308`** · **userVisible** — RememberLearned saves the fetched targets as the workflow edge for the query's from-status unless that status is itself among the targets. **Fix:** Move the learn out of the fetch body: return the targets from the fetch and call RememberLearned only when CompleteSuccess accepted the ticket's generation (have it report acceptance). *open (Issue #3017)*
- **F34 · #2547 (1313841d) · `Source/Core/src/Persistence/LocalCacheManager_PendingQueues.cpp:19`** · **userVisible** — The single-statement queue writes (enqueue, update, transition, claim take-over, delete, conflict mark/resolve, dead-row delete) run under a bare ConnGuard and never call NoteIfCorruption_, so an SQLITE_CORRUPT / SQLITE_NOTADB from them is logged and rethrown without raising corruptionSuspected_. **Fix:** In LoggedQueueOp and the try/catch blocks of LocalCacheManager_PendingQueues.cpp, catch SQLite::Exception first and call NoteIfCorruption_(op, ex) before the rethrow (LoggedQueueOp needs a member or … *open (Issue #2993)*
- **F35 · #2494 (62dbf3d0) · `Source/Core/src/SmatchetGridFieldEditPipeline.cpp:310`** · **userVisible** — A bulk undo cannot restore rows that are no longer in the pane's ticket snapshot, and the history entry is consumed anyway. FilterUndoConflicts deliberately keeps a row it cannot find, but the bulk inverse then runs through StartBulkFieldEdit -> PrepareJobCore, which marks every row missing from … **Fix:** For an inverse job, send rows missing from the snapshot (they carry their own values and conflict base), or put the entry back and say why when no row can be sent. *open (Issue #2998)*
- **F36 · #2432 (60e4ea0e) · `Source/Core/src/SmatchetGridFieldEditPipeline.cpp:590`** · **userVisible** — Every queued PendingFieldEdit carries a full deep copy of its TrackerField (all AllowedValueOptions with four strings and two vectors each, plus RawFieldDefinitionJson). **Fix:** Move the batch into the queue (take it by value / rvalue) and keep the field once per job (shared_ptr<const TrackerField>, or resolve it from bulkFieldEditJobs by BulkJobId at dispatch). *open (Issue #2999)*
- **F37 · #2432 (60e4ea0e) · `Source/Core/src/SmatchetGridFieldEditPipeline.cpp:963`** · **userVisible** — A bulk Add / Remove computes each row's new value set from the pane snapshot, which does not include writes to the same cells that are still queued or in flight. The new rows then replace the queued ones (latest-per-cell), so the earlier job's change is dropped rather than merged **Fix:** When preparing an Add / Remove row, use the values of a queued or in-flight edit of the same cell (same BackendKey, issue, field) as the row's before-set, or refuse a merge-mode job while another … *open (Issue #2997)*
- **F38 · #127 (b5fc1940) · `Source/Core/src/Sync/OfflineQueueService.cpp:243`** · **userVisible** — The four read accessors re-read the cache pointer unlatched and run on MCP / Lua worker threads, so a cache recreate or repair can null it between the check and the call, or destroy the manager under the read. **Fix:** Latch one std::shared_ptr<ISyncCache> cache = deps_.CacheShared() per call in all four accessors and use it for the check and the read *open (Issue #2994)*
- **F39 · #2547 (1313841d) · `Source/Core/src/Sync/OfflineQueueService.cpp:419`** · **userVisible** — SweepOneLegacyPendingCreate deletes the user's queued create when dead-lettering it fails: the catch around cache.ArchivePendingCreate falls back to cache.DeletePendingCreate(pc.Id), counts the row as DeadLettered and leaves only a 200-character payload preview in the log. **Fix:** On archive failure leave the row in pending_creates, count it Untouched, and skip setting the sweep flag for that pass so the next open retries *open (Issue #2995)*
- **F40 · #2583 (08e6ac73) · `Source/Core/src/Sync/OfflineQueueService.cpp:478`** · **userVisible** — QueueCreateOffline does its SQLite INSERT on the caller's thread, and Quick Create's per-frame result poll and the new-issue row's 'Queue offline' button call it from ImGui code, against the Sync leaf invariant. **Fix:** Quick Create: submit with CreateOrQueueIssueAsync (LaunchIssueCreate_ with queueOnNetworkFailure, which queues on its worker under the latched key) and read QueuedOfflineId from the result. *open (Issue #2984)*
- **F41 · #127 (b5fc1940) · `Source/Core/src/Sync/OfflineQueueService.cpp:612`** · **userVisible** — A queued create or field edit deleted in the panel while a replay pass is running is still sent from the pass's in-memory copy; the delete also reports and audits success when no row was removed. **Fix:** Before each send, re-read the row by id (or claim it with a compare-and-set as pending_actions does) and skip it when it is gone or changed *open (Issue #2996)*
- **F42 · #2147 (fb0cdefa) · `Source/Core/src/Sync/TicketSyncService.cpp:185`** · **userVisible** — The empty-full-sync streak is per service instance and survives a backend/site/account swap, a view change and pane-context reuse, so one empty answer on the new namespace passes the repeat-and-persist guard and wipes its cached rows. **Fix:** Reset the count and stamp when the cache key or the session query/view differs from the one that opened the streak (in SwapBackendIfTrackerChanged on backendSwapped, in NoteFullSyncEmptiness by … *open (Issue #3007)*
- **F43 · #986 (5d2a2426) · `Source/Core/src/Sync/TicketSyncService.cpp:736`** · **userVisible** — A non-transient sync failure (refused query, rejected credentials) is retried every 30 s for as long as the pane is visible, with a toast pair and a refused request each time. **Fix:** Pass fetchErrorTransient or the kind to OnStreamingSyncSessionFinished and re-arm only for retryable failures *open (Issue #3008)*
- **F44 · #2494 (62dbf3d0) · `Source/Core/src/TicketFieldEditor.cpp:554`** · **userVisible** — A value the tracker rejected is kept in the session-wide cellFeedbackByKey under issueId|fieldId only, never expires and is not dropped on a backend switch. **Fix:** Scope the kept value by tracker: key cellFeedbackByKey (or at least RejectedValue) by edit.Target.BackendKey as QueuedCellKey does and compare it with the drawing pane's key in … *open (Issue #3000)*
- **F45 · #745 (b728f8af) · `Source/Core/src/TicketFieldEditor_Modal.cpp:476`** · **userVisible** — A seed containing '\r' never equals TextEditor::GetText(), so SetText + Colorize run every frame: the pane is pinned to the top and undo is cleared each frame until the first keystroke rewrites the buffer without CRs; afterwards the buffer always differs from the seed. **Fix:** Strip '\r' once before the text is written to Buffer and BufferSeedShown (SeedLongTextBuffer) and when a draft is restored (RestoreLongTextDraft), so the reseed branch only fires on a real external … *open (Issue #3001)*
- **F46 · #745 (b728f8af) · `Source/Core/src/TicketFieldEditor_Modal.cpp:498`** · **userVisible** — Text typed or pasted past 65,535 bytes is cut silently at a byte offset; one frame later the editor itself is replaced by the cut copy with undo cleared, and the cut text is what the draft keeps and Save sends. No banner, ack gate or toast, and the cut can split a UTF-8 sequence. **Fix:** Reject the overflowing change (restore the previous editor text and say why) or raise a truncation flag that feeds AssessLongTextSaveFidelity; cut on a code-point boundary; pin with a test. *open (Issue #3002)*
- **F47 · #1843 (b13ac769) · `Source/Core/src/TicketFieldEditor_Modal.cpp:636`** · **userVisible** — Every frame in which the buffer changed runs a full Markdown->ADF->Markdown round-trip on the UI thread, so each keystroke in a description above roughly 20-30 KB (ADF or plain kind) exceeds the Pillar 1 frame budget; Split/Preview adds the debounced preview round-trip on top. **Fix:** Debounce the assessment like the preview and force it once before Save (CommitLongTextEdit already refreshes), and share one round-trip result between the preview and the fidelity cache. *open (Issue #3004)*
- **F48 · #2439 (673a37ee) · `Source/Core/src/TicketFieldEditor_Modal.cpp:688`** · **userVisible** — A long-text Save erases the kept draft and closes before the tracker has accepted the write; on a rejected write the typed text survives only in CellWriteFeedback.RejectedValue, which the long-text open path never reads, so the text cannot be brought back. **Fix:** Erase the draft when the write settles successfully (or re-Put it from RejectedValue on failure), or seed OpenLongTextEditor from CellRejectedValue as the inline editor does; add a rejected-save test. *open (Issue #3003)*

### LOW (44), indexed by file

39 are `userVisible`, marked UV; they stay in this ledger and were not filed as Issues.

- `Source/Core/include/AttachmentUncachedStore.h` — #2546:26 (F49, UV)
- `Source/Core/include/EditMetaCacheService.h` — #1461:58 (F50)
- `Source/Core/include/Persistence/LocalCacheDbPathPure.h` — #2547:93 (F51, UV)
- `Source/Core/include/Persistence/LocalCacheLocationMigration.h` — #2547:67 (F52, UV)
- `Source/Core/include/Sync/LocalRefreshGatePure.h` — #2565:39 (F53, UV)
- `Source/Core/src/AppController_CatalogAndFieldEdit.cpp` — #2565:695 (F54, UV)
- `Source/Core/src/AppController_LocalCacheDb.cpp` — #2547:515 (F55, UV), #2547:560 (F56, UV), #2547:607 (F57, UV)
- `Source/Core/src/AppController_LocalCacheRebuild.cpp` — #2583:56 (F58, UV), #2583:441 (F59, UV)
- `Source/Core/src/Commands/Builtin/BuiltinCommands_Offline.cpp` — #100:106 (F60, UV)
- `Source/Core/src/ConnectivityMonitorService.cpp` — #1472:265 (F61, UV), #1472:331 (F62, UV)
- `Source/Core/src/FieldEditPipelineService.cpp` — #1469:266 (F63, UV), #1469:309 (F64, UV), #1469:519 (F65, UV)
- `Source/Core/src/FileIo.cpp` — #2546:177 (F66)
- `Source/Core/src/Persistence/BackendAuditTrail.cpp` — #2613:196 (F67, UV), #2613:242 (F68)
- `Source/Core/src/Persistence/EditMetaCacheService.cpp` — #1461:109 (F69, UV), #2539:219 (F70, UV), #2539:537 (F71, UV), #1461:728 (F72, UV)
- `Source/Core/src/SmatchetGridFieldEditPipeline.cpp` — #2494:186 (F73, UV), #2494:210 (F74), #2494:306 (F75, UV), #962:655 (F76, UV)
- `Source/Core/src/Sync/JqlChangedSincePure.cpp` — #1470:72 (F77, UV)
- `Source/Core/src/Sync/OfflineQueueService.cpp` — #2547:342 (F78, UV), #1226:481 (F79, UV), #854:1170 (F80, UV)
- `Source/Core/src/Sync/TicketSyncService.cpp` — #2024:915 (F81, UV), #31:1037 (F82, UV)
- `Source/Core/src/TicketFieldEditor.cpp` — #2552:554 (F83, UV), #2483:1217 (F84, UV), #1099:1413 (F85, UV)
- `Source/Core/src/TicketFieldEditorLongTextPure.cpp` — #2552:186 (F86, UV)
- `Source/Core/src/TicketFieldEditor_Modal.cpp` — #2439:326 (F87, UV), #745:444 (F88, UV), #745:601 (F89, UV)
- `Source/Core/src/TicketFieldEditor_Worklog.cpp` — #2519:188 (F90, UV), #2519:285 (F91), #2441:457 (F92, UV)

## Batch 34 — Pass B part 1: tracker clients, HTTP and credentials (27 chunks, 2026-12-23) — 1 fixed elsewhere, 166 open

**This is a second look, not a new range. The frontier line in Batch 33 stays as it is.** Pass B reviews the surviving lines of every PR up to #2676 that CodeRabbit did not review, or reviewed only in part, ordered by risk.

Coverage: **17,986 surviving lines from 136 PRs in 27 chunks; 27 returned, 0 missing.** A PR can have more lines in later parts, so no PR is declared clean here. Net: **0 CRITICAL, 16 HIGH, 58 MEDIUM, 93 LOW** (167 findings, 158 `userVisible`). 48 Issues cover the defects at MEDIUM and above that are not already tracked.

**Method.** As in Batch 33, at the same baseline (develop `bd670e901`). Each chunk got two independent reviews by a top model at high effort (correctness; runtime and threading), then an adversarial check of every finding, then two skeptics on each HIGH. One finding was refuted. The code behind each HIGH was read again before its Issue was filed. Nothing was built or run against a live tracker, except small test programs where a finding says so.

**Headlines.** A new issue queued for one Plane project is created in the project now on screen (#2928). A download cut off half way counts as complete (#2929). Jira work logged offline is parked for review instead of being sent (#2930). A Plane edit with the server unreachable freezes the window (#2931). Failed catalog requests replace the saved field options on Plane, Jira and GitHub projects (#2932 to #2934). An attachment address could send the tracker credentials to another host; #2858 fixed that on develop after the baseline.

**Already known, confirmed again and not counted:** a cancelled Linear or GitHub sync downloads every remaining page (#2919); visible labels cells scan all cached tickets on every frame (#2889).

### Actionable set — CRITICAL, HIGH and MEDIUM (74)

Shortened. The full text of all 167 is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl) (`batch: batch-34`).

**HIGH (16)**

- **F1 · #1474 (d071ba7e) · `Source/Core/src/AttachmentAppUpdateService.cpp:92`** · **userVisible** — ExtractHostFromUrl does not strip a userinfo segment: it takes the authority up to the first '/', '?' or '#' and then cuts at the first ':' (line 92), so the text before a password colon is returned as the host. curl/cpr connect to the host after the last '@'. **Fix:** Land PR #2858, or refuse any attachment URL whose authority contains '@', '\' or '%' before the allowlist; add tests for the ':x@' and '[..]@' forms on the pre-check and the effective-URL recheck. *fixed (#2858, merged after the baseline)*
- **F2 · #1852 (bac3cd66) · `Source/Core/src/Tracker/GitHubClient.cpp:467`** · **userVisible** — A failed Projects v2 board fetch (Transport, 5xx, rate limit) is returned as Ok(native fields) + Warning. All three catalog consumers apply it as a complete live catalog **Fix:** Return Err with the board error's kind when it IsRetryable() so the keep/restore-snapshot paths run; keep the Warning degrade for permanent failures (board not found, missing scope). *open (Issue #2934)*
- **F3 · #1211 (402998ea) · `Source/Core/src/Tracker/JiraActivityFeed.cpp:75`** · **userVisible** — Discovery JQL upper bound `updated <= "<today>"` means updated <= today 00:00, so every issue touched today is excluded from the User Info activity feed, with all its earlier in-window changelog entries. **Fix:** Drop the upper `updated` clause (TimestampInWindow already trims per entry) or emit `updated < "<dayTo + 1 day>"`; update the pinned test string. *open (Issue #2940)*
- **F4 · #1035 (8a02d450) · `Source/Core/src/Tracker/JiraIssueMutation.cpp:441`** · **userVisible** — JiraClient::AddWorklog drops the provably-not-sent evidence on a DNS / proxy / connect failure, so an unsent Jira worklog is stored ambiguous and parked in needs_review instead of staying pending and replaying on reconnect (Pillar 6). **Fix:** Return ClassifyRejectedTrackerResponse(response, outError) at JiraIssueMutation.cpp:438-441 (it already wraps the 2xx-other guard and the throttled-403 check) *open (Issue #2930)*
- **F5 · #1453 (809b3053) · `Source/Core/src/Tracker/LinearIssueMutation.cpp:247`** · **userVisible** — LinearClient::AddIssueCommentPlain reports every failure of the resolve hop (line 247) and of commentCreate (line 258) as InvalidRequest, so an unreachable host, a timeout, a 429 and a 5xx lose their kind. **Fix:** In AddIssueCommentPlain pass &status to ResolveIssueUuid and return ClassifyRejectedHttpStatus(status, msg) when status != 200 *open (tracker parity plan from #2879, D6)*
- **F6 · #1486 (31df4eb0) · `Source/Core/src/Tracker/LinearMutationPure.cpp:142`** · **userVisible** — BuildIssueCreateInput refuses every create when teamId is empty, and its only caller (LinearClient::BuildCreatePayload, LinearIssueMutation.cpp:180) passes cfg.LinearTeamId verbatim with no fallback to the team key. **Fix:** In LinearClient::BuildCreatePayload resolve the team UUID when cfg.LinearTeamId is empty (ResolveCatalogTeamId with cfg.LinearTeamKey / draft.ProjectKey, or carry the resolved id with the catalog), … *open (tracker parity plan from #2879, D1)*
- **F7 · #1142 (a7f43b69) · `Source/Core/src/Tracker/PlaneActivityFeed.cpp:59`** · **userVisible** — ScanIssueActivities treats every non-200 on the per-issue /activities/ GET the same way: LOG_WARN and return, with no error kind kept. A transport failure (status 0), 401/403 or an exhausted 429 is therefore swallowed for every remaining work item, and FetchUserActivity still returns Ok with … **Fix:** Make ScanIssueActivities return a TrackerError classified where the response is in hand (ClassifyRejectedHttpStatus / status 0 = Transport). *open (Issue #2944)*
- **F8 · #98 (3c50fb21) · `Source/Core/src/Tracker/PlaneFieldCatalog.cpp:494`** · **userVisible** — PlaneClient::FetchFieldCatalog reports Ok when the states, cycles, members or labels request fails after the project resolved: the failure and its Transport kind become an unread Warning string, the client's id caches are overwritten with empty or truncated lists, and callers apply and save the … **Fix:** Carry a classified TrackerError out of AppendPagedResults; when a built-in phase fails with a retryable kind return Err so callers keep the cached catalog, never overwrite a non-empty cached list … *open (Issue #2932)*
- **F9 · #98 (3c50fb21) · `Source/Core/src/Tracker/PlaneIssueMutation.cpp:83`** · **userVisible** — UpdateIssueFields (lines 83-88) and CreateIssue (lines 362-365) run ResolvePlaneProject while holding planeCacheMutex_. That call is a paginated HTTP GET (up to 100 pages, 5 s connect / 30 s overall timeout, 3 attempts with backoff per TunableLimits.h:60-65). **Fix:** Resolve into locals outside the lock and publish under a brief lock, as FetchIssuesStreamedImpl already does (PlaneIssueSearch.cpp:517-537). *open (Issue #2931)*
- **F10 · #98 (3c50fb21) · `Source/Core/src/Tracker/PlaneIssueMutation.cpp:229`** · **userVisible** — Assignee writes use the key 'assignee' with a single string (BuildFieldPayload line 229, BuildCreatePayload line 491). The Plane work-item resource carries assignees as the array 'assignees' of user ids, which is the shape this repo's own reader consumes (PlaneIssueMappingPure.cpp:56 reads … **Fix:** Send {"assignees": [<user id>]} (empty array to clear), resolving a display name to its account id through cachedUsers_; do the same in BuildCreatePayload. *open (tracker parity plan from #2879, D4)*
- **F11 · #98 (3c50fb21) · `Source/Core/src/Tracker/PlaneIssueMutation.cpp:362`** · **userVisible** — PlaneClient::CreateIssue never uses the draft's project. BuildCreatePayload puts no project in the payload, and CreateIssue posts to whatever project id is in the shared member planeProjectId_ (falling back to the active view's query from ConfigManager::Load() only when that member is empty). **Fix:** Resolve the target project inside the create from the draft's ProjectKey (carry it in the payload or as an argument and call ResolvePlaneProject for it) instead of reading the shared planeProjectId_ … *open (Issue #2928)*
- **F12 · #98 (3c50fb21) · `Source/Core/src/Tracker/PlaneIssueMutation.cpp:453`** · **userVisible** — AddIssueToSprint (and BuildFieldPayload's 'sprint' branch, line 240) PATCH the work item with {"cycle": <cycle id>}. A Plane work item has no writable 'cycle' field; cycle membership is set through the cycle's own cycle-issues endpoint. **Fix:** POST the issue id to /cycles/<cycle id>/cycle-issues/ through TrackerPostLogged instead of patching the work item, and classify its response. *open (tracker parity plan from #2879, D4)*
- **F13 · #98 (3c50fb21) · `Source/Core/src/Tracker/PlaneIssueMutation.cpp:460`** · **userVisible** — BuildCreatePayload serializes summary, description, priority, status, type, parent and assignee only. The built-in 'labels' field is in the Plane catalog as an editable, non-custom field (PlaneFieldCatalog.cpp:266) and FetchIssueEditMeta reports it as serializable by this builder, but nothing here … **Fix:** Serialize labels in BuildCreatePayload: split the draft value, map each name to its id through cachedLabels_ (as BuildFieldPayload does) and emit the 'labels' array; add a doctest pinning it. *open (tracker parity plan from #2879, D4)*
- **F14 · #1023 (a406c696) · `Source/Core/src/Tracker/PlaneIssueMutation.cpp:508`** · **userVisible** — BuildUpdatePayload returns BuildCreatePayload's output unchanged, and that builder always emits create defaults: 'name' (empty string when the draft has no summary, line 463) and 'priority' ('medium' when the draft has no priority, line 474). **Fix:** Give Plane its own update builder that emits only the fields present in the draft (as JiraClient::BuildUpdatePayload does), with no create defaults. *open (tracker parity plan from #2879, D4)*
- **F15 · #1219 (2e0940ad) · `Source/Core/src/Tracker/PlaneIssueMutation.cpp:535`** · **userVisible** — ResolvePlaneCommentsUrl calls ResolvePlaneProject (paginated HTTP GET, 5 s connect timeout x 3 attempts) inside the planeCacheMutex_ lock_guard opened at line 532. **Fix:** Do the project resolve on local strings before taking the lock, then take the lock only to publish the id and read keyToId. *open (Issue #2931)*
- **F16 · #39 (7597fd7f) · `Source/Core/src/Tracker/TrackerHttpClient.cpp:65`** · **userVisible** — ClassifyTrackerResponse (Source/Core/src/Tracker/TrackerHttpClient.cpp:40-68) classifies by status alone; response.error.code is read only by ResponseProvesRequestNotSent, and only when status_code <= 0. **Fix:** In ClassifyTrackerResponse, when response.error.code != cpr::ErrorCode::OK classify Transport whatever the status (RequestNotSent stays as computed, so a POST is still not resent). *open (Issue #2929)*

**MEDIUM (58)**

- **F17 · #1471 (90c9924c) · `Source/Core/include/ITrackerIssueReader.h:184`** · **userVisible** — The default FetchIssuesChangedSince (and the twin default FetchIssueKeysForView at line 207) refuses any fetch whose warning string is non-empty, treating every warning as 'not an authoritative snapshot'. **Fix:** Refuse only on truncation (`!full` or a structured capped flag); keep translator/advisory warnings out of the authoritative-snapshot test. Apply the same change to GitHubClient.cpp:372. *open (Issue #2941)*
- **F18 · #32 (4b64ae0d) · `Source/Core/include/TrackerError.h:25`** · **userVisible** — A GitHub primary rate limit (403, x-ratelimit-remaining: 0, no Retry-After) is classified Auth instead of RateLimited. **Fix:** In TrackerHttpClient.cpp IsThrottled403, also treat a 403 with x-ratelimit-remaining: 0 as RateLimited, and route the GitHub status-only call sites through ClassifyRejectedTrackerResponse so they see … *open (Issue #2937)*
- **F19 · #1474 (d071ba7e) · `Source/Core/src/AttachmentAppUpdateService.cpp:552`** · **userVisible** — The installer download path is built with the ANSI API (GetTempPathA, line 552) and opened with a narrow std::ofstream (line 563), then verified via CP_ACP and launched with ShellExecuteA. **Fix:** GetTempPathW, open through the wide/UTF-8 file helper, pass the wide path to WinVerifyTrust and launch with ShellExecuteW. *open (Issue #2973)*
- **F20 · #1786 (a0e16db6) · `Source/Core/src/Config/ConfigManager_Secrets.cpp:220`** · **userVisible** — ApplySecretPersist's ClearBoth arm (DecideSecretPersist: value empty -> ClearBoth, lines 195-197 and 219-222) erases the on-disk `*_enc` ciphertext whenever the in-memory secret is empty, and the Win32 LoadSecretFields leaves the in-memory secret empty when CryptUnprotectData fails on a present … **Fix:** Record per field in LoadSecretFields that a non-empty *_enc failed to decrypt (also for jira_backends[].token_enc) and have the Win32 save leave that key untouched while the in-memory value is still … *open (Issue #2953)*
- **F21 · #1834 (c0fd3ac4) · `Source/Core/src/Diagnostics/EngineHostContext.cpp:38`** · **userVisible** — The 128 KB inbound cap (kMaxSnapshotBytes, line 18) is below what the first-party Unreal host can legitimately send, and the reject path (lines 38-42) keeps the previous snapshot instead of clearing or trimming. **Fix:** Bound the payload on the plugin side by dropping the oldest log lines until it fits the documented cap (or raise the core cap to the producer's real worst case), and on a rejected push clear the … *open (Issue #2974)*
- **F22 · #1852 (bac3cd66) · `Source/Core/src/Tracker/GitHubClient.cpp:141`** · **userVisible** — The Projects v2 board catalog is fetched once per GitHubClient and never refreshed; FetchFieldCatalog, FetchIssueEditMeta, every sync's value join and the write path all reuse that first copy until the app restarts or the tracker/site changes. **Fix:** Refetch in FetchFieldCatalog (the explicit refresh) and at the start of a full sync or after a bounded age; replace the cache on success and fall back to the cached copy only when the refetch fails. *open (Issue #2960)*
- **F23 · #1852 (bac3cd66) · `Source/Core/src/Tracker/GitHubClient.cpp:185`** · **userVisible** — A failed Projects v2 catalog or item-values request is reported as an empty value map, so the sync saves every fetched issue without pv2.* values and the previously cached project-field values are deleted from the grid and the SQLite cache (Pillar 6: a failed fetch never wipes cached data). **Fix:** Return 'values unknown' instead of an empty map and, on that outcome, carry each resident row's pv2.* values forward (as CarryForwardLazyComments does for comments) before the save *open (Issue #2934)*
- **F24 · #1033 (d5eed664) · `Source/Core/src/Tracker/GitHubClient.cpp:342`** · **userVisible** — #1852 joined Projects v2 values only in FetchIssues / FetchIssuesStreamed; FetchIssuesForKeys (lines 332-343) still returns FetchIssuesForKeysViaRestApi rows with no pv2.* values (FetchIssuesChangedSince at 345-373, untagged, has the same gap). **Fix:** When ProjectV2Configured, enrich FetchIssuesForKeys (and FetchIssuesChangedSince) rows with the board values (per-issue projectItems lookup or the sync join) *open (Issue #2935)*
- **F25 · #1852 (bac3cd66) · `Source/Core/src/Tracker/GitHubClient.cpp:542`** · **userVisible** — GitHubClient::FetchIssueEditMeta returns Ok with a map that has no pv2.* ids when EnsureProjectV2Catalog fails (lines 540-547 have no else branch). EditMetaCacheService::FetchEditMeta (EditMetaCacheService.cpp:485-496) marks any Ok result loaded=live=true **Fix:** When the board is configured and its catalog fetch fails with a retryable kind, return Err with that kind so EditMetaCacheService records a backoff and stays optimistic, instead of Ok with a … *open (Issue #2934)*
- **F26 · #1217 (3c10e1d1) · `Source/Core/src/Tracker/GitHubClient.cpp:628`** · **userVisible** — AddIssueCommentPlain classifies a failed POST with TrackerErrorFromHttpStatus(status, msg), unlike CreateIssue in the same file (ClassifyRejectedTrackerResponse). **Fix:** return ClassifyRejectedTrackerResponse(resp, msg); as CreateIssue does, with a test for 403 + Retry-After and for a connect failure. *open (Issue #2937)*
- **F27 · #1033 (d5eed664) · `Source/Core/src/Tracker/GitHubIssueSearch.cpp:685`** · **userVisible** — FetchIssuesForKeysViaRestApi fails the whole batch on the first bad key and discards the tickets already fetched; the bulk-import hydration caller batches all preview keys, so one deleted or malformed key blocks hydration of every other row and the batch is re-sent after each backoff. **Fix:** Make the batch tolerant per key: skip a malformed or 404 key (log / collect it) and return Ok with the tickets that resolved *open (Issue #2961)*
- **F28 · #1199 (da9ae2a0) · `Source/Core/src/Tracker/GitHubIssueSearchMapping.cpp:20`** · **userVisible** — The description cap is 65536 bytes while the limit it mirrors is 65536 characters; a multi-byte body within GitHub's limit is still clipped silently, and the byte-offset resize can leave an incomplete UTF-8 sequence that makes strict JSON serialization throw. **Fix:** Cap at the real worst case (4 * 65536 bytes) or rely on the response-size guards; if a cap stays, trim back to a UTF-8 code-point boundary and record a truncation cue *open (Issue #2955)*
- **F29 · #1852 (bac3cd66) · `Source/Core/src/Tracker/GitHubProjectsV2.cpp:43`** · **userVisible** — A retryable GraphQL condition reported inside errors[] at HTTP 200 (rate limit, transient execution failure) is classified InvalidRequest, so an online project-field edit is refused instead of queued and a replayed queued edit is archived as rejected instead of retried. **Fix:** Read errors[].type in RunProjectV2Query and return the rate-limit kind for RATE_LIMITED (and a retryable kind for server-side execution errors); keep InvalidRequest for validation errors. *open (Issue #2936)*
- **F30 · #387 (a41a59d7) · `Source/Core/src/Tracker/GitHubQueryFromJql.cpp:155`** · **userVisible** — An unquoted value containing '/', '+', ':' or non-ASCII bytes is truncated at the first such byte, so the GitHub search filters on a different label / user; silently when no word follows. **Fix:** Scan a value after an operator up to whitespace / ')' / ',' instead of the identifier alphabet, or drop the whole qualifier with a warning; add doctests for '/', '+', ':' and UTF-8 values. *open (Issue #2942)*
- **F31 · #1029 (1cc98f9b) · `Source/Core/src/Tracker/IssueCreatePipeline.cpp:85`** · **userVisible** — A failed post-create / post-update status transition or sprint add is only logged: the result stays Ok with no error, the failure is not surfaced and a retryable failure is not queued. **Fix:** Carry post-step failures (field id + TrackerError) in IssueCreateResult and show them beside AttachmentFailures; queue a retryable status / sprint edit through the field-edit queue. *open (Issue #2939)*
- **F32 · #959 (0a73c249) · `Source/Core/src/Tracker/IssueDraft.cpp:320`** · **userVisible** — Dead-letter restore turns a queued UPDATE into a create: the fresh-create scrub drops ExistingIssueKey on every restored pending_creates row, but bulk-import (and Lua) updates are queued in the same table. **Fix:** Keep ExistingIssueKey when the archived draft is an update (restore it as the same update), or mark the row kind at enqueue and scrub only rows queued as creates *open (Issue #2938)*
- **F33 · #1138 (49932ed8) · `Source/Core/src/Tracker/JiraActivityFeed.cpp:59`** · **userVisible** — TimestampInWindow compares the leading 10 chars of the history `created` stamp (Jira returns it in the requesting user's profile time zone, e.g. `2026-06-12T08:00:00.000+1000`) against dayFrom/dayTo, which the caller computes as UTC dates (IsoDateUtcDaysAgo). **Fix:** Compare instants, not day prefixes: parse `created` with its offset to epoch and compare against epoch bounds, or have the caller pass an open upper bound (empty dayTo) for a window ending now. *open (Issue #2940)*
- **F34 · #1138 (49932ed8) · `Source/Core/src/Tracker/JiraActivityFeed.cpp:208`** · **userVisible** — activityCancel_ is polled only between page requests and between issues; it is never handed to the HTTP layer. The page GET (line 215, a later-changed context line) goes through TrackerGetJsonOrLogError -> TrackerGetLogged with no `cancelled` callback, so one request can run … **Fix:** Pass the cancel flag as the `cancelled` callback of the GET. TrackerHttpRequestWithRetry polls it only before each attempt and during backoff (TrackerHttpClient.cpp, loop after :112), so this bounds … *open (Issue #2963)*
- **F35 · #1640 (ff6c05d7) · `Source/Core/src/Tracker/JiraClient.cpp:50`** · **userVisible** — ClassifyReachabilityProbe (TrackerHttpClient.cpp:106-110) sends Kind::Unknown, which is every 3xx/1xx response, to TransportDown, so a Jira or Plane base URL that answers with a redirect reads as offline instead of the reachable auth-or-config error it produced before #1640. **Fix:** In ClassifyReachabilityProbe treat Kind::Unknown with Status() > 0 as ReachableAuthOrConfigError; add 3xx rows to tests/Core/JiraClientHttp.test.cpp. *open (Issue #2962)*
- **F36 · #2225 (4c234aa9) · `Source/Core/src/Tracker/JiraIssueSearch.cpp:744`** · **userVisible** — FetchChildrenOfKeysReportingTruncation returns Ok with truncated=false when it skipped a child row it could not map, so the full-body children hop is treated as complete and a child cached by an earlier sync is stale-purged although the tracker still has it. **Fix:** Set `truncated = true` (or a separate incomplete flag) in the `if (!AppendCachedTicketFromJiraSearchIssue(...))` branch so FetchHierarchyHop marks the hop Incomplete *open (Issue #2964)*
- **F37 · #2140 (c5f29453) · `Source/Core/src/Tracker/JqlSuggestEnginePure.cpp:168`** · **userVisible** — While a JQL input is focused with the caret in a user-field value token, every frame walks the whole user roster and heap-copies each name (and usually e-mail) to case-fold it, unless the prefix fills both result buckets. **Fix:** Cache the user rows keyed on (lower-cased prefix, roster identity) and rebuild only when one changes, or match through the shared allocation-free matcher (TextMatchPure.h with one … *open (Issue #2965)*
- **F38 · #1453 (809b3053) · `Source/Core/src/Tracker/LinearClient.cpp:370`** · **userVisible** — BuildBrowseUrl always returns an empty string, on the stated assumption that the stored 'url' field drives the browse action. Only the context-menu path (SmatchetGridUiSupport.cpp:202) reads that field. **Fix:** Make the ID double-click use the row's cached url first (the KeyTargetUrl helper), and compose from cfg.LinearWorkspaceUrl + '/issue/' + key for a key with no cached row *open (Issue #2956)*
- **F39 · #1453 (809b3053) · `Source/Core/src/Tracker/LinearClient.cpp:430`** · **userVisible** — ResolveCatalogTeamId returns cfg.LinearTeamId whenever it is set and never looks at the projectKey the caller asked for. FetchFieldCatalog(cfg, projectKey) therefore returns the configured team's states, members, labels and projects for any requested team key, and FieldCatalogCache stores them … **Fix:** When projectKey is non-empty and differs from cfg.LinearTeamKey, resolve the team by projectKey (teams lookup) instead of short-circuiting on cfg.LinearTeamId *open (Issue #2957)*
- **F40 · #1453 (809b3053) · `Source/Core/src/Tracker/LinearClient.cpp:490`** · **userVisible** — The catalog query asks for states, labels, members and projects with no 'first' argument and no cursor loop, so Linear returns only its default page (50 nodes) of each connection. **Fix:** Page each connection (first: 250 with pageInfo{hasNextPage endCursor}) until exhausted, or at least request first: 250 and surface a warning when hasNextPage is true *open (tracker parity plan from #2879, D7)*
- **F41 · #1453 (809b3053) · `Source/Core/src/Tracker/LinearClient.cpp:518`** · **userVisible** — The Linear field catalog contains only status, assignee, labels, priority and project. 'summary' and 'description' are never added, although LinearMutationPure::BuildIssueUpdateInput implements both (title / description). **Fix:** Add summary and description text fields to the catalog (as GitHubClient::FetchFieldCatalog does) and include them in the FetchIssueEditMeta success map, using one shared id list for the success and … *open (tracker parity plan from #2879, D7)*
- **F42 · #1453 (809b3053) · `Source/Core/src/Tracker/LinearClient.cpp:539`** · **userVisible** — FetchIssueEditMeta answers a constant question with a live network fetch. It calls FetchFieldCatalog (one POST for the whole team catalog, plus a second teams lookup POST when only Team Key is configured, ResolveCatalogTeamId line 439) and nothing caches the result in the client. **Fix:** Return the all-true map without a request (static ids, like GitHub), or derive it from the already cached field catalog; at minimum memoize the catalog/team id per client. *open (Issue #2958)*
- **F43 · #1453 (809b3053) · `Source/Core/src/Tracker/LinearIssueSearch.cpp:138`** · **userVisible** — Any text clause is applied as a title-only filter. LinearQueryFromJql.cpp IsTextField folds text/summary/title/description into one SearchTerm (and a second text clause overwrites the first), and BuildIssueFilter writes it to filter.title.containsIgnoreCase with no warning. **Fix:** Keep the field with the term: summary/title -> title, description -> description.containsIgnoreCase, text -> or:[title, description] (or searchableContent) *open (Issue #2943)*
- **F44 · #1453 (809b3053) · `Source/Core/src/Tracker/LinearIssueSearch.cpp:183`** · **userVisible** — ParseIssuesPage tests body-parse failure before the HTTP status, so any response without a JSON body is reported as 'Linear returned invalid JSON' whatever the status. **Fix:** Check httpStatus != 200 first; on an unparseable non-200 body use ExtractLinearErrorMessage / DescribeRejectedHttpStatus (with the transport message for status <= 0) *open (Issue #2959)*
- **F45 · #1755 (11bdfa9f) · `Source/Core/src/Tracker/LinearIssueSearch.cpp:276`** · **userVisible** — The structured classification keys only on the HTTP status: every fatal on HTTP 200 becomes Parse and every 4xx becomes InvalidRequest. Linear reports refusals through GraphQL errors[] (rate limiting as extensions.code RATELIMITED, by Linear's documentation on HTTP 400 **Fix:** When errors[] matched, classify from errors[].extensions.code (RATELIMITED -> RateLimited, AUTHENTICATION_ERROR/FORBIDDEN -> Auth, else InvalidRequest) *open (Issue #2959)*
- **F46 · #1453 (809b3053) · `Source/Core/src/Tracker/LinearQueryFromJql.cpp:89`** · **userVisible** — ParseInList strips ')' only when it is the last character of the raw value and never stops at the list's own closing parenthesis, and ProcessClause skips its OR rejection for IN / NOT IN clauses. **Fix:** In ParseInList find the list's own closing ')' with a quote-aware scan; if anything but whitespace follows it, AddWarning and drop the clause (or run the top-level ' or ' check on that remainder for … *open (Issue #2943)*
- **F47 · #1453 (809b3053) · `Source/Core/src/Tracker/LinearQueryFromJql.cpp:185`** · **userVisible** — Each Handle* writes its filter key by plain assignment, so a second clause on the same field replaces the first without a warning. The same holds for the text term at line 282 (r.SearchTerm = value) and status eq at line 171. **Fix:** Before each assignment detect an already-set key: fold repeated status != into nin, repeated labels = into an `and` list (or labels every), or AddWarning that the earlier clause was dropped. *open (Issue #2943)*
- **F48 · #1219 (2e0940ad) · `Source/Core/src/Tracker/PlaneCommentMappingPure.cpp:35`** · **userVisible** — CommentAuthor falls back to the raw `created_by` value, which is a user UUID, when `actor_detail.display_name` is absent. PlaneClient::FetchIssueComments (PlaneIssueMutation.cpp:596) sends only per_page/cursor - no expand - and nothing resolves the id against the member roster, and the comments … **Fix:** Resolve `actor` / `created_by` through the Plane member roster the client already loads (or send expand=actor and read the expanded `actor` object), and fall back to empty so the UI's unknown-author … *open (Issue #2969)*
- **F49 · #98 (3c50fb21) · `Source/Core/src/Tracker/PlaneFieldCatalog.cpp:492`** · **userVisible** — FetchFieldCatalog for an explicitly passed project overwrites the client-wide Plane project id and option caches that every mutation and probe trusts without re-resolving, so a catalog fetch for another project redirects writes for the grid's rows. **Fix:** Keep the resolved id local to FetchFieldCatalog, or key the id and option caches by project and have the mutation paths resolve the project of the issue being written (create then needs the project … *open (Issue #2928)*
- **F50 · #1817 (4c0ea374) · `Source/Core/src/Tracker/PlaneFieldCatalog.cpp:542`** · **userVisible** — FetchIssueEditMeta reports Plane custom properties (and the dormant 'type'/'parent' ids at line 511) as editable, but PlaneClient::BuildFieldPayload cannot serialize them, so every inline, bulk or conflict-resolution edit of a custom field is rejected with 'Field not supported for update in Plane: … **Fix:** Have PlaneClient::BuildFieldPayload emit {"properties":{<uuid>:value}} for field.IsCustom through BuildPlaneCustomProperties (one-field catalog), or leave customs unreported in FetchIssueEditMeta … *open (tracker parity plan from #2879, D13)*
- **F51 · #1817 (4c0ea374) · `Source/Core/src/Tracker/PlaneFieldCatalog.cpp:549`** · **userVisible** — A failed project resolve or customs enumeration in FetchIssueEditMeta is returned as a successful built-ins-only answer, which the edit-meta cache stores as live and final, replacing a correct scope entry and its saved copy, with the error kind discarded so no backoff or retry applies. **Fix:** Return Err(resolveClassified) when the resolve fails with a retryable kind, and have FetchPlaneCustomFields report a classified failure separately from 'no customs' (402 plan gate stays Ok with … *open (Issue #2932)*
- **F52 · #1029 (1cc98f9b) · `Source/Core/src/Tracker/PlaneIssueMutation.cpp:106`** · **userVisible** — UpdateIssueFields resolves a visual key only through the in-memory keyToId_ map, which starts empty on every launch and is filled only at the END of a streamed fetch (PlaneIssueSearch.cpp:590-594; cleared on a project change at :539). **Fix:** On a map miss resolve the UUID from the cached ticket or with a by-key fetch before failing, and return a retryable or not-sent error when the key is merely not loaded yet so the queue keeps the row. *open (tracker parity plan from #2879, D5)*
- **F53 · #1219 (2e0940ad) · `Source/Core/src/Tracker/PlaneIssueMutation.cpp:550`** · **userVisible** — ResolvePlaneCommentsUrl has the same permanent TrackerErrorInvalidRequest on a keyToId miss, for both reading and posting comments. The map is empty after every restart until a full fetch completes and is cleared on a project switch, while the grid already shows cached rows keyed by visual key. **Fix:** Same as the UpdateIssueFields case: look the UUID up on a miss and classify an unresolved key as retryable/not-sent. *open (tracker parity plan from #2879, D5)*
- **F54 · #98 (3c50fb21) · `Source/Core/src/Tracker/PlaneIssueSearch.cpp:569`** · **userVisible** — Real as stated; the defect is the early return at :568-570 (the cited :592 is the block it skips). It is worst when a page fails every time (a page over the 4 MB parse cap, invalid JSON, a server 5xx on one page): no sync ever reaches the merge, so no row of that project can be edited in the … **Fix:** Merge localKeyToId on every exit after the page loop started: run the merge before `if (loop.HardFailed) return summary;`, or drop the early return and let the hard-failure path fall through to :590. *open (tracker parity plan from #2879, D5)*
- **F55 · #1817 (4c0ea374) · `Source/Core/src/Tracker/PlaneIssueSearch.cpp:670`** · **userVisible** — Real as stated. Extra fact: the same call re-points the client at the cfg project and clears keyToId_ (:534-540), and PlaneIssueMutation.cpp:83-106 resolves a visual key only through planeProjectId_/keyToId_, so the replayed write for A-5 would also fail with InvalidRequest while the client is on … **Fix:** Resolve the project per key from its identifier prefix against the workspace project list and fetch per project *open (Issue #2928)*
- **F56 · #98 (3c50fb21) · `Source/Core/src/Tracker/PlaneIssueSearch.cpp:728`** · **userVisible** — Real as stated. The empty-slug error on a first setup is not cached, so a second sync succeeds; a list read from the old workspace is cached for 5 minutes in the new client. Not executed: whether the worker always beats the save. **Fix:** Give the Plane project lookup the live configuration of the operation (bind PlaneClient to the cfg passed to DefaultTrackerBackendFactory::Create, as GitHub and Linear are, or add a cfg-taking lookup … *open (Issue #2970)*
- **F57 · #2440 (79baaa7a) · `Source/Core/src/Tracker/TrackerDateTimeFieldEditor.cpp:304`** · **userVisible** — Ctrl+Enter in the full picker also presses whatever button the keyboard cursor is on, because the nav activation ImGui raises for Enter (whatever the modifiers) is left in place. **Fix:** When HandleCalendarKeys takes Ctrl+Enter, drop the nav activation for the frame (g.NavActivateId = g.NavActivateDownId = g.NavActivatePressedId = 0, as DialogReadKeys does) before the quick picks, … *open (Issue #2947)*
- **F58 · #2440 (79baaa7a) · `Source/Core/src/Tracker/TrackerDateTimeFieldEditor.cpp:591`** · **userVisible** — Ctrl+Enter applies the full picker although the 'Type a date' row holds text that does not read and the Apply button is disabled for that reason. **Fix:** Gate the key like the button: `applyByKey && !g_typedDateRow.BlocksApply && footer == PickerAction::None`, and put the caret back in the row when it is blocked. *open (Issue #2947)*
- **F59 · #2441 (3d1ff166) · `Source/Core/src/Tracker/TrackerDateTimeFieldEditor.cpp:669`** · **userVisible** — The worklog dialog saves on the previous start date when the date field holds text that does not read at the moment of Ctrl+Enter or a click on Save. The only sign is a warning toast while the dialog closes. **Fix:** Let RenderGenericDatePicker report a rejected typed date (out-param or a query by id) and have HandleWorklogSave refuse while it is set, keeping the text, the inline error and the caret, as plain … *open (Issue #2945)*
- **F60 · #897 (d8086591) · `Source/Core/src/Tracker/TrackerDateTimeFieldEditor.cpp:986`** · **userVisible** — A mouse click on the generic date field or its time field opens the dropdown popup in the same frame, and the popup's focus takes the caret away from the field. Typed dates (#2441) and free-typed times are reachable only by keyboard navigation into the field. **Fix:** Do not open the dropdown from a click on the text field (keep the calendar button; give the time field a button or ArrowDown), or open both popups with ImGuiWindowFlags_NoFocusOnAppearing so the … *open (Issue #2946)*
- **F61 · #643 (feb9d903) · `Source/Core/src/Tracker/TrackerFieldCatalog.cpp:255`** · **userVisible** — The per-board sprint loop does not stop on a transport or rate-limit failure and has no cancel token, so an outage costs the full retry window for every remaining board, and quitting waits for the loop. **Fix:** Break on status <= 0 / 429 / 5xx with a LOG_WARN, continue only on a per-board 4xx, and pass a cancel predicate into the catalog GETs. *open (Issue #2967)*
- **F62 · #643 (feb9d903) · `Source/Core/src/Tracker/TrackerFieldCatalog.cpp:374`** · **userVisible** — The roster is duplicated into every user-type field and serialized into the catalog cache file, which the loader rejects above 4 MB, so the offline catalog snapshot is lost on sites with a few thousand users. **Fix:** Keep the roster once (TrackerFieldCatalogResult::Users) and resolve user-type options at the point of use, or strip roster-derived options from user-type fields before the snapshot save and re-attach … *open (Issue #2954)*
- **F63 · #643 (feb9d903) · `Source/Core/src/Tracker/TrackerFieldCatalog.cpp:429`** · **userVisible** — A catalog whose enrichment GETs failed after /field succeeded is returned as a full success, so it replaces the live catalog and the offline snapshot (Pillar 6: failed fetch cached as final). **Fix:** Report enrichment failures (a Partial flag or Warning on TrackerFieldCatalogResult for retryable kinds) and have ApplyFieldCatalogInto skip SaveCatalogSnapshot and carry the previous options forward … *open (Issue #2933)*
- **F64 · #643 (feb9d903) · `Source/Core/src/Tracker/TrackerFieldCatalogPure.cpp:488`** · **userVisible** — Sprint options are read from the first response page of each board only, so sprints past the page size are silently missing from the Sprint field's options. Behaviour predates the #643 split; the tagged helper keeps it by dropping isLast. **Fix:** Return the last-page flag from CollectSprintOptionsFromPage (isLast true, or values missing/empty) and loop the caller over startAt with a page cap, as DiscoverSprintBoardIds does *open (Issue #2968)*
- **F65 · #121 (39f91de7) · `Source/Core/src/Tracker/TrackerFieldPayloadPure.cpp:262`** · **userVisible** — ParseNumberValue accepts the non-finite spellings std::stod accepts (nan, inf, infinity, any case and sign) and hex. json(double NaN/inf) serialises as null, so the write clears the field and reports success instead of failing with 'Invalid numeric value'. **Fix:** Return the empty Optional when !std::isfinite(parsed); preferably accept only a plain decimal so 0x10 is refused. Add doctest cases for nan / inf / 0x10 (Jira and Plane builders). *open (Issue #2948)*
- **F66 · #633 (2c755687) · `Source/Core/src/Tracker/TrackerFieldPayloadPure.cpp:510`** · **userVisible** — An array field given its values as one comma-joined element (the Jira new-issue draft, ticket.set_field) is built as a single item named by the whole text, so two or more components / versions / multi-select options cannot be created or set; one value works. **Fix:** In BuildArrayValue, when an element matches no option as a whole, split it on commas before AppendArrayItem (or split in the three single-element callers when field.IsArray). *open (Issue #2949)*
- **F67 · #2441 (3d1ff166) · `Source/Core/src/Tracker/TrackerFieldValueParseExplain.cpp:340`** · **userVisible** — ParseDurationTokens returns DurationSuccess with a zero total when the text holds only separators (spaces, ',', '+', the word 'and'), so non-duration text is committed as "0m" instead of getting the inline error. **Fix:** In ParseDurationTokens count the number tokens read and return DurationFailure(DurationUnexpectedText, s, 0, s.size()) when none was read *open (Issue #2950)*
- **F68 · #2441 (3d1ff166) · `Source/Core/src/Tracker/TrackerFieldValueParseExplain.cpp:861`** · **userVisible** — KeyFromUrl uses the host only to recognise github.com; a key on an issue route of any other host is returned, IssueReferenceParse carries no host, and TrackerFieldPayloadPure::ExtractIssueKey turns the link into the parent key for whatever tracker the write goes to. **Fix:** Return the URL host in IssueReferenceParse and have the write callers (parent payload, issue update) refuse a link whose host is not the target site's *open (Issue #2971)*
- **F69 · #2441 (3d1ff166) · `Source/Core/src/Tracker/TrackerInputNormalisePure.cpp:72`** · **userVisible** — On a Jira Server/Data Center host the 'jira/<app>' rule treats /jira/projects, /jira/issues and /jira/servicedesk as Cloud app routes and drops the /jira context path, against the header's promise. **Fix:** Drop 'projects', 'issues', 'servicedesk' from kJiraApps (kRoutes already cuts at them one segment later, keeping /jira), keeping only Cloud-only app segments *open (Issue #2972)*
- **F70 · #114 (59282a7d) · `Source/Core/src/Tracker/TrackerLabelsPure.cpp:17`** · **userVisible** — ParseCsv splits the stored label string on every comma, but the mappers join label names with ', ' unescaped (GitHubIssueSearchMapping.cpp CollectLabels, LinearIssueMappingPure JoinLabelNames). **Fix:** Carry labels as a list (or an escaped join) from the mappers through the editor AND stop the comma re-split in TrackerFieldPayloadPure.cpp BuildLabelsValue for list-typed input *open (Issue #2951)*
- **F71 · #1092 (01b3b3fd) · `Source/Core/src/Tracker/TrackerQuerySuggestCommon.cpp:12`** · **userVisible** — The completion token is ASCII-only. Typing any non-ASCII letter or '@' in a value ends the token, the engine leaves value mode, and neither catalog rows nor the live user search are produced. **Fix:** Widen the token boundary only: accept bytes >= 0x80 (and '@' in value position) in the replace-range walk (lines 287-292), TokenizeJqlPrefix and ParsePlaneValueContext, through a separate predicate. *open (Issue #2966)*
- **F72 · #1609 (5014dc6b) · `Source/Core/src/Tracker/TrackerQuerySuggestCommon.cpp:338`** · **userVisible** — SortAndCapQuerySuggestions sorts every candidate row with a per-character tolower comparator and only then cuts to the cap (80). The engines feed it uncapped lists: AppendFieldCatalog emits one row per catalog field and AppendValueSuggestions (lines 241-253) emits up to two rows per user option … **Fix:** Cap before sorting (std::partial_sort / nth_element to the cap, or stop appending once enough rows exist), fold each option once instead of per predicate, and have the host rebuild only when buffer, … *open (Issue #2965)*
- **F73 · #2074 (4c5ec40b) · `Source/Core/src/Tracker/TrackerSetupPure.cpp:112`** · **userVisible** — The #2074 guard rests on 'an install that has already latched reachability has a user who chose read-only deliberately'. That is false on a fresh install: ReadOnlyMode=true is the first-run default (ConfigManager_Load.cpp:1439-1441) and the connectivity monitor latches BackendHasBeenReachable … **Fix:** Distinguish the first-run default from a user choice (for example a persisted 'read-only set by user' bit, or have the first reachability latch clear a never-user-set default) instead of keying the … *open (Issue #2952)*
- **F74 · #2035 (52640de2) · `Source/Standalone/SmatchetCrashHandler.cpp:278`** · **userVisible** — The on-demand self-dump writer is installed only on the real-window GUI boot. The --ephemeral boot that every --spawn child uses never installs it, so on Windows debug.dump_self on a spawned instance always answers available:false and writes nothing, although the wedged spawn child is the … **Fix:** Call smatchet::InstallSelfDumpProvider() in standalone::Initialize (StandaloneAppBootstrap.cpp, after SetupRuntimePaths at :564 and before InitAppAndPlugins at :638 starts the MCP plugin), and add a … *open (Issue #2975)*

### LOW (93), indexed by file

84 are `userVisible`, marked UV; they stay in this ledger and were not filed as Issues.

- `Source/Core/include/Diagnostics/SelfDump.h` — #2035:49 (F75, UV)
- `Source/Core/include/Tracker/TrackerDateTimePure.h` — #119:44 (F76, UV), #119:120 (F77, UV)
- `Source/Core/include/Tracker/TrackerFieldCatalogPure.h` — #552:6 (F78)
- `Source/Core/include/Tracker/TrackerFieldSchema.h` — #6:91 (F79, UV)
- `Source/Core/src/AiErrorRedact.cpp` — #1439:158 (F80, UV), #165:197 (F81, UV)
- `Source/Core/src/AttachmentAppUpdateService.cpp` — #2546:235 (F82, UV), #2546:512 (F83, UV), #1474:520 (F84, UV), #1474:580 (F85, UV)
- `Source/Core/src/Diagnostics/BugReportBody.cpp` — #993:215 (F86, UV)
- `Source/Core/src/Diagnostics/EngineContextFormat.cpp` — #1834:76 (F87, UV), #1834:90 (F88, UV)
- `Source/Core/src/Tracker/FieldCatalogCache.cpp` — #2296:630 (F89, UV), #2296:831 (F90, UV)
- `Source/Core/src/Tracker/GitHubClient.cpp` — #983:1032 (F91, UV), #1852:1089 (F92, UV)
- `Source/Core/src/Tracker/GitHubIssueSearch.cpp` — #1755:302 (F93, UV)
- `Source/Core/src/Tracker/GitHubMutationPure.cpp` — #1829:98 (F94, UV)
- `Source/Core/src/Tracker/GitHubProjectsV2Pure.cpp` — #1852:19 (F95, UV), #1852:147 (F96, UV), #1852:224 (F97, UV), #1852:406 (F98, UV), #1852:420 (F99, UV)
- `Source/Core/src/Tracker/GitHubQueryFromJql.cpp` — #387:483 (F100, UV)
- `Source/Core/src/Tracker/IssueCreatePipelineHelpers.cpp` — #103:15 (F101, UV), #103:21 (F102, UV)
- `Source/Core/src/Tracker/IssueTableSerializer.cpp` — #897:228 (F103, UV)
- `Source/Core/src/Tracker/JiraActivityFeed.cpp` — #1138:40 (F104, UV), #1138:196 (F105, UV), #1138:198 (F106, UV), #1138:237 (F107, UV)
- `Source/Core/src/Tracker/JiraIssueMappingPure.cpp` — #1007:38 (F108)
- `Source/Core/src/Tracker/JiraIssueMutation.cpp` — #1035:373 (F109, UV)
- `Source/Core/src/Tracker/JiraIssueSearch.cpp` — #897:322 (F110, UV), #897:494 (F111, UV)
- `Source/Core/src/Tracker/JiraUserAndMeta.cpp` — #1138:609 (F112, UV)
- `Source/Core/src/Tracker/JqlQueryValidatePure.cpp` — #2519:165 (F113, UV), #2441:189 (F114, UV)
- `Source/Core/src/Tracker/LinearClient.cpp` — #1453:69 (F115, UV), #1453:137 (F116, UV), #1755:437 (F117, UV), #1453:450 (F118, UV)
- `Source/Core/src/Tracker/LinearClientHelpers.cpp` — #1453:213 (F119), #1453:226 (F120, UV)
- `Source/Core/src/Tracker/LinearIssueSearch.cpp` — #1453:200 (F121, UV), #1453:348 (F122, UV), #1453:362 (F123, UV)
- `Source/Core/src/Tracker/LinearMutationPure.cpp` — #1486:184 (F124, UV), #1486:233 (F125)
- `Source/Core/src/Tracker/LinearQueryFromJql.cpp` — #1453:73 (F126, UV), #1453:94 (F127, UV), #1453:163 (F128, UV), #1677:303 (F129, UV)
- `Source/Core/src/Tracker/PlaneActivityFeed.cpp` — #1142:58 (F130, UV)
- `Source/Core/src/Tracker/PlaneCustomPropertyPure.cpp` — #1730:51 (F131, UV), #1730:76 (F132, UV)
- `Source/Core/src/Tracker/PlaneFieldCatalog.cpp` — #1817:523 (F133, UV), #1817:534 (F134, UV)
- `Source/Core/src/Tracker/PlaneFieldCatalogPure.cpp` — #647:100 (F135, UV), #647:106 (F136, UV)
- `Source/Core/src/Tracker/PlaneIssueMutation.cpp` — #98:487 (F137, UV)
- `Source/Core/src/Tracker/PlaneIssueSearch.cpp` — #647:308 (F138, UV), #116:654 (F139), #116:671 (F140, UV)
- `Source/Core/src/Tracker/ProjectResolver.cpp` — #1138:70 (F141, UV)
- `Source/Core/src/Tracker/QueryFacetClausesPure.cpp` — #2543:167 (F142, UV), #2543:585 (F143, UV), #2543:594 (F144, UV)
- `Source/Core/src/Tracker/TrackerDateTimeFieldEditor.cpp` — #897:923 (F145, UV)
- `Source/Core/src/Tracker/TrackerDateTimePure.cpp` — #119:58 (F146, UV)
- `Source/Core/src/Tracker/TrackerFieldCatalog.cpp` — #643:222 (F147), #643:252 (F148, UV)
- `Source/Core/src/Tracker/TrackerFieldCatalogPure.cpp` — #122:25 (F149), #643:217 (F150, UV)
- `Source/Core/src/Tracker/TrackerFieldPayloadPure.cpp` — #121:342 (F151), #2441:356 (F152, UV)
- `Source/Core/src/Tracker/TrackerFieldValueParseExplain.cpp` — #2441:329 (F153, UV), #2441:376 (F154, UV), #2441:738 (F155, UV)
- `Source/Core/src/Tracker/TrackerHttpUtils.cpp` — #1235:75 (F156, UV), #1212:134 (F157, UV)
- `Source/Core/src/Tracker/TrackerInputNormalisePure.cpp` — #2441:150 (F158, UV), #2441:181 (F159, UV), #2441:316 (F160, UV)
- `Source/Core/src/Tracker/TrackerLabelsPure.cpp` — #114:63 (F161, UV)
- `Source/Core/src/Tracker/TrackerQuerySuggestCommon.cpp` — #1092:14 (F162, UV), #2140:222 (F163, UV), #2140:222 (F164, UV), #1609:279 (F165, UV)
- `Source/Standalone/SmatchetCrashHandler.cpp` — #1533:79 (F166), #1099:137 (F167, UV)

## Batch 33 — #2677–#2845 + late #2585, #2635, #2648, #2656, #2662, #2663, #2665, #2667 (133-unit sweep, 2026-12-23) — 0 fixed, 197 open

Coverage: **133 PRs as 133 units — 94 reviewed (60 with findings, 34 clean), 32 with no review surface, 7 fully superseded, 0 errored, 0 died.** Net: **3 CRITICAL, 6 HIGH, 36 MEDIUM, 152 LOW** (197 findings, 97 `userVisible`). 32 were filed as Issues (ADR-0014), each named on its row below. **The frontier is now #1–#2845 contiguous for PRs merged when the work-list was cut (2026-12-23, develop at `bd670e901`); the next sweep resumes from #2846, plus #2796, #2802, #2805, #2806, #2808, #2810, #2813, #2816, #2817, #2818, #2819, #2820, #2823, #2824, #2825, #2827, #2828, #2829, #2830, #2831, #2832, #2835, #2837, #2839, #2840, #2842, #2843, #2844 (open below the frontier at the cut).**

**Range.** Work-list computed by `historical-review-worklist.sh --range 2677 2845 --json` against the GitHub merged list: *{authoritative: 125, scraped: 125, missed: [], covered: 125, units: 125}*, plus the eight PRs Batch 32 carried forward, all merged since. CodeRabbit had reviewed the merged code of 10 of the 133 PRs in full and 6 in part; for the other 117 no review was found, so this batch is the first independent read of most of it.

**Method.** `git blame` at the baseline attributed every surviving line to its PR. The lines were split along file boundaries into 80 chunks (47 product, 5 gate scripts, 19 tests, 9 docs). Each chunk got an independent review by a top model at high effort (13 of the first 16 product chunks got two or more), then an adversarial check of every finding, then two skeptics on each CRITICAL or HIGH. 80 of 80 chunks returned. The checks refuted 4 raw findings and adjusted 54. The main code path behind every filed Issue was also read by hand at the baseline. Nothing was reproduced by running the app, and no build or test suite was run.

> **Young-slice caveat.** The range spans merges 0 to 15 days old, so nearly every introduced line is alive.

**Single-pass caveat.** A repeat review of one chunk found one of four known problems, so a clean result here means one careful read, not proof of absence.

**Severity note.** The CRITICAL findings are all file work on the UI thread, which the review checklist fixes at CRITICAL. In practice they need a slow disk or a large file to be noticed, so their Issues are P2.

**Headlines.** Opening a downloaded attachment runs programs and scripts without a warning (#2888). A replayed offline create can be sent again when its queue row cannot be deleted (#2892). A create that fails inside its task closes the app and can lead to a duplicate issue (#2900). Leaving a tab saves an unconfirmed search over the view's saved query (#2918). A pane stays empty offline after a Jira site switch although its rows are cached (#2899). On the test side, most attachment-row and description-composer UI cases are skipped in CI and count as passed.

### Actionable set — CRITICAL, HIGH and MEDIUM (45)

Problem and fix, shortened. The full text of all 197 is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl) (`batch: batch-33`, keyed by `pr` + `file` + `line`, with a `disposition` field and the check's evidence in `verify`).

**CRITICAL (3)**
- **F1 · #2730 (4c7255f2) · `Source/Core/src/AppController_LuaBindings.cpp:696`** · **userVisible** — RunLuaSetupScript does a stat, a full file read (up to 8 MiB) and a SHA-256 on the UI thread, reachable from the Scripting window's Run button draw path. The checklist fixes this class at Critical. Pre-existing before #2730, which rewrote the read but left it on the frame. **Fix:** Read and hash on a LaunchBackgroundTask worker (as ApproveAndRunLuaSetupScriptAsync does) and post the bytes to the main thread for the consent decision and RunLuaSetupChunk_ → **Issue #2905 (P2).**
- **F2 · #2775 (1866d254) · `Source/Core/src/Commands/Builtin/BuiltinCommands_Config.cpp:301`** · **userVisible** — config.set and tickets.monitor run their config file read-modify-write on the calling thread; from the command palette that is the UI thread inside an ImGui draw. **Fix:** When the handler runs on the UI thread with a frame loop, do SetConfigKey on a worker (config-save worker or LaunchBackgroundTask), post ApplyLiveKeyWrite and the outcome (toast) back to the UI thread and return at … → **Issue #2891 (P2).**
- **F3 · #2662 (fed1c233) · `Source/Core/src/LuaScriptLibraryService.cpp:130`** · **userVisible** — ListLuaScriptFiles is a synchronous directory walk reached from the Scripting window's draw path roughly three times a second while the Scripts tab is visible. Critical by the checklist's fixed class **Fix:** Fix in the caller (LuaConsolePlugin.cpp:255-265): enumerate in a LaunchBackgroundTask worker and swap scriptList_ from a completion post, or rescan only on explicit events (window open, save, Reload) instead of a frame … → **Issue #2906 (P2).**

**HIGH (6)**
- **F4 · #2667 (af1d456c) · `Source/Core/include/PaneSyncKickPolicy.h:41`** · **userVisible** — A sync kick whose request is queued behind the pane's running session drops its cache seed (installed key A != seed key B) and nothing re-publishes it when the queued sync later installs B's backend and clears the roster. **Fix:** Keep the seed's site key (or the rows) on the context when the installed site differs and publish from the backend-installed completion (notePaneBackendInstalled_ -> resume on the UI thread, which runs after … → **Issue #2899 (P1).**
- **F5 · #2804 (d3626971) · `Source/Core/src/AttachmentAppUpdateService.cpp:381`** · **userVisible** — A downloaded attachment with a tracker-user-chosen name and extension is handed to the OS default handler with no file-type policy and no download mark, so the link policy from the same PRs is bypassed for files. **Fix:** Classify the stored file name in a pure helper next to SanitizeFileName (allow-list of passive document, image and archive types, or a deny-list of executable, script, shortcut and location-file types) → **Issue #2888 (P1).**
- **F6 · #2740 (ec8c01b6) · `Source/Core/src/Tracker/TrackerLabelsEditor.cpp:70`** · **userVisible** — RenderLabelsFieldEditor builds the suggestion list (CollectLabelSuggestions: a scan of every ticket in GetActiveTicketsSnapshot with a by-value GetFieldValue copy and a ParseCsv allocation per ticket, then a case-folding sort of the pooled labels) before the ArmThenPopupCellGate early return. **Fix:** Move the CollectLabelSuggestions call below the ArmThenPopupCellGate return, inside the BeginCombo branch, so only the one open combo pays it (and use GetFieldValueRef in the scan) → **Issue #2889 (P1).**
- **F7 · #2767 (ce7f52c6) · `docs/plans/active/tab-keys-wave.md:128`** · **userVisible** — The plan closes audit #143's open question with 'closing a pane drops neither ... No guard is added'. In fact closing the focused tab while the unsaved-query strip is up silently commits the unconfirmed query to the saved view and removes the way back. **Fix:** Fix the code at the shared path: in viewsActivateView, before ViewState.Activate, when viewsDirty and viewsOriginalSnapshot.Id is the outgoing active view, put the snapshot Jql back (or ask), then clear viewsDirty and … → **Issue #2918 (P1).**
- **F8 · #2797 (11e178fb) · `scripts/dev/test-ui-attachment-draft-row.sh:51`** — No workflow runs scripts/dev/test-ui-attachment-draft-row.sh, the only place the AttachmentDraftRow group gets the offline-first fixture backend. In the bucket-E `ui_test.run --all` lane (no fixture env) 19 of the 20 registered cases (not 16) log SKIP and return, so they count as passed without running. **Fix:** Enrol the driver in a fixture-backed hard bucket-E step (plan S8). The existing hard loop exports SMATCHET_TEST_JIRA_BACKEND_FIXTURE=basic-grid.json, which line 44's default would inherit, so give the driver its own …
- **F9 · #2782 (d817cb35) · `scripts/dev/test-ui-description-composer.sh:51`** — Same hole as the attachment driver: the DescriptionComposer people-popup cases (People_* on the create surfaces from #2782 and the Comments post box from #2791) need the offline-first fixture this driver sets, and no workflow runs the driver. **Fix:** Enrol the driver in a hard bucket-E step with offline-first.json, with a driver-owned fixture variable so the loop's exported basic-grid.json cannot replace it (line 44 currently inherits the ambient …

**MEDIUM (36)**
- **F10 · #2779 (eed665f0) · `Source/Core/src/Sync/OfflineQueueService.cpp:1584`** · **userVisible** — As claimed. After IssueCreatePipeline::Run returns Ok, FinishReplayedCreate deletes the pending_creates row through RunCreateCacheMutation; when the delete throws, the function counts a failure and returns (OfflineQueueService.cpp:1583-1594). **Fix:** As proposed, in two layers. Keep an in-process set of pending-create ids whose create returned Ok, and have ReplayOneCreate only retry the delete for those (never the pipeline). → **Issue #2892 (P1).**
- **F11 · #2662 (fed1c233) · `Source/Core/src/Tracker/TrackerFieldValueParser_Changelog.cpp:134`** · **userVisible** — ParseChangelogHistory cuts fromValue/toValue with a byte-level resize(200) and ParseChangelog cuts the raw fallback with resize(16000). A cut inside a multi-byte UTF-8 sequence stores invalid UTF-8 in fieldValues["history"]; any strict nlohmann dump() of that string throws type_error.316. **Fix:** Replace both value cuts with TruncateUtf8WithEllipsis(value, maxValueLength) and the raw fallback cut with TruncateUtf8WithEllipsis(raw, kMaxRawChangelogChars) (StringUtil.h:47) → **Issue #2890 (P1).**
- **F12 · #2838 (6846b172) · `Source/Core/src/Ui/SmatchetNewIssueDraftUi.cpp:1057`** · **userVisible** — PollNewIssueCreateResult calls get() before clearing the in-flight latch and without a try/catch. When the create worker throws, the background-task firewall abandons it, the promise dies unset and get() throws std::future_error (broken_promise) on the UI thread. **Fix:** In PollNewIssueCreateResult move the future into a local and clear d.newIssueCreateInFlight before get() → **Issue #2900 (P1).**
- **F13 · #2751 (b0d7ed00) · `Source/Core/include/Ui/GridUndoPure.h:60`** · **userVisible** — History::Push enforces kMaxEntries (50) by erasing entries.begin() only, so a group (the entries one command recorded, taken back together by TakeNewest + TakeMate) is evicted one entry at a time. **Fix:** Evict by group: when the cap drops an entry with a non-zero GroupId, drop every entry of that group on that stack (or count the cap in commands, with a separate bound on entries per group so one wide command cannot … → **Issue #2911 (P2).**
- **F14 · #2779 (eed665f0) · `Source/Core/src/AppController_LocalCacheDb.cpp:872`** · **userVisible** — The staging store is one folder per user-data directory, and only the default cache file is treated as its owner for deletion, but a run on another database (--db-path, SMATCHET_DB_PATH, config db_path) can still stage copies and queue rows that name them. **Fix:** Make ownership symmetric: refuse to stage and queue staged attachments when the open cache is not the default file, or give a non-default database its own store root (or an owner marker in staged.json) so a run sweeps … → **Issue #2894 (P2).**
- **F15 · #2814 (30fce24b) · `Source/Core/src/AppController_LuaBindings.cpp:707`** · **userVisible** — A hooks reload re-bases the held-back fingerprint to the bytes now on disk, so Approve and run approves and runs a version the editor never showed, with no refusal. After a refusal, a second click approves the changed bytes even if the user never reloaded them. **Fix:** Pass the fingerprint of the editor's loaded text into ApproveAndRunLuaSetupScriptAsync and refuse unless the worker's bytes match it → **Issue #2901 (P2).**
- **F16 · #2730 (4c7255f2) · `Source/Core/src/AppController_LuaScriptFiles.cpp:143`** · **userVisible** — The approve worker pushes into LuaConsole::ErrorItems through the error sink with no synchronization while the UI thread reads and iterates that vector each frame: a data race, and a use-after-free when the push_back reallocates. The root cause is the sink at LuaConsolePlugin.cpp:688, which breaks the errorSinks_ contract **Fix:** Fix the sink once so every worker caller is covered: make the LuaConsolePlugin error sink post to the main thread, or give LuaConsole a mutex-guarded pending queue drained at the top of Draw. → **Issue #2902 (P2).**
- **F17 · #2709 (bafdbbda) · `Source/Core/src/ChildProcessSpawn.cpp:146`** · **userVisible** — On Windows, SpawnDetached builds the --spawn child's environment as a narrow block from GetEnvironmentStringsA (OEM code page per Microsoft's documentation) and passes it to CreateProcessA without CREATE_UNICODE_ENVIRONMENT, which decodes it with the ANSI code page. **Fix:** Build the block from GetEnvironmentStringsW as UTF-16, compare names case-insensitively in wide form, append extraEnv converted from UTF-8, and pass it with CREATE_UNICODE_ENVIRONMENT through CreateProcessW with … → **Issue #2908 (P2).**
- **F18 · #2713 (a5b865df) · `Source/Core/src/ClipboardImagePure.cpp:183`** · **userVisible** — ParseDibHeader places the pixels of a BI_BITFIELDS DIB with a 52/56/108/124-byte header directly after the header. A CF_DIBV5 that Windows synthesizes with BI_BITFIELDS (from CF_BITMAP or a 40-byte BI_BITFIELDS CF_DIB) repeats the three colour masks as 12 bytes between the header and the pixels, so the block is 12 bytes longer … **Fix:** In ParseDibHeader, for BI_BITFIELDS with headerSize > 40: when size >= headerSize + colorsUsed*4 + 12 + stride*height and the 12 bytes after the header equal the header's red, green and blue masks, add 12 to the pixel … → **Issue #2909 (P2).**
- **F19 · #2662 (fed1c233) · `Source/Core/src/LuaScriptLibraryService.cpp:123`** · **userVisible** — On Windows the scripts root is ANSI bytes, the listing decodes it as UTF-8 through ghc and returns UTF-8 names, and the reads open with a narrow ANSI ifstream. A non-ASCII root breaks the listing silently; a non-ASCII file name breaks the read. **Fix:** One encoding for these paths: publish a UTF-8 asset directory from the bootstrap (GetModuleFileNameW converted to UTF-8), build paths with ghc::filesystem::u8path and open with ghc::filesystem::ifstream. → **Issue #2904 (P2).**
- **F20 · #2730 (4c7255f2) · `Source/Core/src/LuaScriptLibraryService.cpp:498`** · **userVisible** — A script path that is not valid UTF-8 reaches approved_lua_scripts unchecked, the strict dump throws type_error.316, Update rethrows, and none of the three consent callers catches. The `stored` flag they rely on is never reached. **Fix:** Catch around the three consent Update calls (Err for approve and revoke, WARN and continue for the seed) and skip or reject a path that is not valid UTF-8 before it enters ApprovedLuaScripts, or serialise with a … → **Issue #2903 (P2).**
- **F21 · #2751 (b0d7ed00) · `Source/Core/src/SmatchetGridFieldEditPipeline.cpp:1276`** · **userVisible** — A second Ctrl+Z (or Ctrl+Y) on the same cell, pressed before the first one's inverse write has been applied, takes the next entry, reads the not-yet-updated cell as a foreign change, drops the step for good and shows 'Not undone / Not redone: The value changed since it was saved'. **Fix:** Before taking, answer StillSaving when the pane has a Pending entry on the other stack: add a History query (for example PanePending(paneId, stack)) and check it in RunNewestEntry and in UndoGridEntryById, which reaches … → **Issue #2893 (P2).**
- **F22 · #2710 (7f442dd6) · `Source/Core/src/Tracker/JiraIssueMutation.cpp:684`** · **userVisible** — The upload's only abort path is this client's `mutationCancel_` token, read here and polled by the progress callback in `TrackerPostMultipartFileLogged`; otherwise the transfer runs to `cpr::Timeout{attachment_upload_timeout_ms}` (300 s default, 900 s max). **Fix:** Call SetMutationCancelToken(app_.automationShutdownCancel_) on the incoming backend's Mutations() in GridContextDepsAdapter::SetBackend (GridContextDepsAdapter.cpp:197), and move automationShutdownCancel_->store(true) … → **Issue #2895 (P2).**
- **F23 · #2751 (b0d7ed00) · `Source/Core/src/Ui/GridPastePure.cpp:215`** · **userVisible** — ResolveCellClear decides Required from TrackerField::IsRequired plus four hard-coded fields (summary, project, status, issue type). IsRequired is written only by the Plane catalog **Fix:** Pass the row's required field ids into the verdict: look up the issue type's RequiredFieldIds (app.GetTrackerIssueTypeCreateMeta(), matched by project and issue type as BuildDraftRequiredFieldIds does) in RunClear and … → **Issue #2910 (P2).**
- **F24 · #2751 (b0d7ed00) · `Source/Core/src/Ui/SmatchetGridFacetChipsUi.cpp:438`** · **userVisible** — DeleteKeyElsewhere is raised only in a frame where a facet chip is the focused item. Chip ids depend on the index alone (PushID(i) + "...###facet_chip"), so after Delete removes the chip at the last index (or the only chip) no item carries the focused id, the flag stays false while the pane window keeps keyboard focus, and the … **Fix:** After a Delete removal, hand keyboard focus to the neighbouring chip (or the + Filter button when none is left) and keep DeleteKeyElsewhere raised until that focus lands → **Issue #2913 (P2).**
- **F25 · #2725 (0252ad04) · `Source/Core/src/Ui/SmatchetPreferencesUi.cpp:2164`** · **userVisible** — The first-run Connect save stands down only on the single frame the close gate arms the guard modal. prefsTrackerCloseGuardOpen is cleared in that same frame, so a green Connect probe that lands on any later frame saves every staged edit underneath the open 'Unsaved changes' modal, and Discard no longer discards anything. **Fix:** Stand down for the whole time the modal is up, not just the arming frame: test ImGui::IsPopupOpen("Unsaved changes###PrefsTrackerCloseGuard") in addition to the arm flag (or hold a session flag from the gate until the … → **Issue #2914 (P2).**
- **F26 · #2760 (cea267a5) · `Source/Core/src/Ui/SmatchetUI_MainMenu.cpp:396`** · **userVisible** — Edit > Copy maps the focused pane's row selection through pane.filteredIndices, which the pane built against its own latched snapshot, but reads the cells from the snapshot the menu bar fetched this frame. When the two snapshots differ in row positions, the clipboard holds the cells of other issues. **Fix:** Copy from the snapshot the indices were built against: pass *pane.ticketsSnapshot (null-checked) instead of ctx.tickets, or leave a copy request on the pane for its draw to run after the remap, as Cut and Paste do (and … → **Issue #2915 (P2).**
- **F27 · #2741 (7b335bf9) · `Source/Plugins/Whisper/WhisperPreferencesPage.cpp:339`** · **userVisible** — An armed push-to-talk capture has no focus / text-input gate and no longer ends on a refused key, so an abandoned capture commits the next Ctrl/Alt/Win chord typed anywhere while the page draws as the OS-global hotkey, saves it and re-registers the swallowing hook. **Fix:** Gate the capture on the Preferences window having focus and no active text item (io.WantTextInput / GetActiveID), and disarm when focus leaves the row; keep stay-armed for a refused key pressed into the capture itself. → **Issue #2907 (P2).**
- **F28 · #2811 (41f26af3) · `tests/Core/LinearIssueSearchHttp.test.cpp:241`** · **userVisible** — A cancelled Linear fetch keeps downloading every remaining page. LinearClient::FetchIssuesStreamed gives shouldCancel only to StreamedPageEmitter, which drops the rows; FetchIssuesViaGraphQl has no cancel parameter, does not check between pages and does not pass a token to TrackerPostLogged. **Fix:** Add a cancel callback to FetchIssuesViaGraphQl, check it before each page, pass it to TrackerPostLogged, and leave FullSyncCompleted false when it fired. Do the same for GitHub's FetchIssuesViaRestApi. → **Issue #2919 (P2).**
- **F29 · #2767 (ce7f52c6) · `Source/Core/src/Commands/PaneCommands.cpp:101`** · **userVisible** — pane.focus has no Required parameter since #2767, so the palette never opens its argument form for it and always dispatches it with empty args; the handler then fails with 'Give exactly one of id, index or last.' The command is still listed in the palette, which lists every registered command. **Fix:** Give the palette a declarative way to know a command cannot run bare (a flag on Command, or an 'at least one of' parameter group) and open the argument form for it → **Issue #2916 (P3).**
- **F30 · #2775 (1866d254) · `Source/Core/src/Config/ConfigManager_Save.cpp:428`** · **userVisible** — A failed ConfigManager::Update hands its file-read image to the save worker; the retry is written as ConsentSource::Disk, so KeepPendingKeysLocked takes the image's target value as a newer UI choice and settles the pending key although the live config never learned of it. **Fix:** Mark an Update-originated requeue as file-derived (flag on the queued snapshot) and write its retry without KeepPendingKeysLocked, as ConsentSource::Image does → **Issue #2896 (P3).**
- **F31 · #2695 (3d6644d2) · `Source/Core/src/Ui/ExternalUrlOpen.cpp:35`** · **userVisible** — On the attachment URL fallback the worker cannot learn whether the link opened, the refusal or failure toast is skipped off the UI thread, and the UI then claims the file was opened in the browser. **Fix:** Return the Open result through AppController::OpenUrl and the deps seam, set fellBackToUrl only when the launch started, and toast the launch failure from the PostToMainThread completion otherwise. → **Issue #2897 (P3).**
- **F32 · #2751 (b0d7ed00) · `Source/Core/src/Ui/SmatchetActiveProjectGridKeys.cpp:324`** · **userVisible** — SelectActiveColumn (Ctrl+Space) empties sel.Rows but leaves the identity mirror (KeepIssueIds / KeepRows / PrimaryIssueId) holding the rows the user just deselected. The mirror is only dropped by the next frame's SyncRows **Fix:** Drop the mirror with the rows at the three key-handler sites: after sel.Rows.clear() at Keys.cpp:324 and :238, and after sel.ClearAll() at Keys.cpp:112, call sel.SyncRows(rowCount, shownIds) (Rows is empty, so it clears … → **Issue #2912 (P3).**
- **F33 · #2781 (41f2b401) · `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp:1657`** · **userVisible** — Ctrl+Enter (view.dashboard.apply) pressed while the Views dashboard's inline title field is being edited saves the view under its old name and throws the typed name away. **Fix:** In viewsApplyAndSync (before MergeDraftEditsOntoSaved at :1361), when d.viewsTitleEditing is set, copy the edge-trimmed d.viewNameBuf into d.viewDraft.Name → **Issue #2917 (P3).**
- **F34 · #2778 (52b37647) · `docs/guides/keyboard-shortcuts.md:522`** · **userVisible** — The guide says Ctrl+Z on the grid never undoes a toast from another pane or window. That is false when the focused grid shows no rows: the key handler returns before it claims the chord, so the toast manager undoes the newest toast of any pane. Line 280 makes the same promise for a focused grid. **Fix:** In drawActiveProjectGridCursorKeys, run the eligibility check and ApplyUndoRedoKeys before the empty-grid return, since undo and redo need no shown row. → **Issue #2920 (P3).**
- **F35 · #2635 (511ede9d) · `.github/actions/cr-finding-gate/action.yml:1151`** — Real fail-open, but the root cause is older than #2635 and the severity is MEDIUM. decide() reads reviews(first:100) (oldest first) and never checks reviews.pageInfo.hasNextPage before the two reads that pick the arm: n_reviews (line 864, older code) and the v1_on_sha layout probe (lines 1151-1163, #2635). **Fix:** Read `reviews.pageInfo.hasNextPage == false` once after the fetch and refuse both success paths when it is not true: the n_reviews==0 / cr_ctx SUCCESS pass (line 1097) and the v1_on_sha=false header parse (line 1167) …
- **F36 · #2745 (a085bfef) · `.github/workflows/doc-validation.yml:784`** — The Test-first (characterization) step judges a PR by the MERGE-BASE copy of project.config.json (.github/workflows/doc-validation.yml:772-773 for the rule config, :781 for `blocking`) and reds only when that copy AND the develop tip both say blocking=true (:784). **Fix:** Read both the rule config and `blocking` from the base-branch tip (`git show origin/$BASE_REF:project.config.json`): the PR can neither edit nor choose it, and one develop commit still rolls every open PR back to WARN.
- **F37 · #2721 (9fa08625) · `AI_POLICY.md:88`** — The charter contradicts the layer rules on ship-loop exception 6 under autonomous mode. AI_POLICY.md:88-93 (and line 64) says a reachable human still gets the escalation question and only an unattended run answers it itself. **Fix:** Make the two agree. Open PR #2837 does it by dropping the carve-out from AI_POLICY.md and bumping the layer to 5b2c5f3, whose rules say the procedure applies whether or not a human is reachable.
- **F38 · #2695 (3d6644d2) · `Source/Core/src/Ui/ExternalUrlOpen.cpp:95`** · **userVisible** — ExternalUrlOpen::Open is called from ImGui click handlers on the UI thread (MarkdownPreviewRender.cpp:710, AppController::OpenUrl) and launches synchronously: ShellExecuteW at :95, and on POSIX system_opener::Launch at :113, which takes g_childrenMutex and calls posix_spawnp while holding it (SystemOpener.cpp:81-85). **Fix:** Measure the Windows call; move it to a worker if it exceeds the Pillar 2 bound, else record the argument in the plan. In SystemOpener, spawn outside g_childrenMutex and lock only to record the pid.
- **F39 · #2738 (eefbe66e) · `Source/Core/src/Win32FileDropTarget.cpp:344`** · **userVisible** — Drop blocks the UI thread inside the drag source's IDataObject::GetData (file list at line 344, text at line 377) for as long as the source takes, with no bound and no cue drawn by the app; a slow call is only logged afterwards. Real, but already accepted in the plan and tracked as open debt. **Fix:** As the debt entry proposes: use IDataObjectAsyncCapability when the source offers it, marshal the data object to a worker, call GetData and the parser there and post the result back through the existing seam
- **F40 · #2662 (fed1c233) · `docs/plans/active/duration-parser-unification.md:21`** — The plan's edit-path premise is stale. Since #2441 the worklog dialog reads typed durations with the tolerant layer and sends the canonical text, so `1.5h` is accepted as `1h 30m`; the `sVal <= 0` check and the "Invalid Time spent format" message are gone. #2662 rewrote line 21 later and only re-pointed the file path. **Fix:** Rewrite lines 21, 32, 40, 61 and 106: typed input is canonicalised by TrackerParseExplain (#2441) and stays out of scope.
- **F41 · #2822 (bd670e90) · `docs/self-improvement/categories/applied.md:116`** — 17 tooling entries were archived in applied.md as 'applied (2026-12-22)', fixed by agent-layer PRs #43/#48/#50/#51/#52/#53, but the host still pins the layer at e673658 (layer PR #42), which contains none of them. **Fix:** Land a pointer bump to layer commit 3850367 or later (open PR #2837 pins 5b2c5f3 and #2870 pins 20a18a035, both contain all six layer PRs; #2856 pins c1e6a55, which has only #43 and is not enough).
- **F42 · #2708 (a2a9e8dd) · `scripts/dev/lib/ui-test-driver.sh:231`** — ui_test_reap_lingering is documented as "Windows CI only" (lines 70-74) but its only guard is that tasklist and taskkill exist, which is true on every Windows machine. It then force-kills every process named Smatchet.exe with its tree (line 237), not the child this run spawned. **Fix:** Make the function match its contract: return early unless CI is set, or better reap only the spawned child (record its PID, or match the process by the run's --mcp-port / SMATCHET_USER_DATA) instead of the image name.
- **F43 · #2719 (a6b132a5) · `tests/Core/AppControllerPaneOwnedPersist.posix.test.cpp:537`** — OfflineAwareBackendFactory ignores trackerType and returns a default FakeTrackerClient, whose GetTrackerType() is "fake". TicketSyncService::SwapBackendIfTrackerChanged compares that with the config's "Jira", so every sync session on these panes, same site included, swaps the backend, bumps backendGeneration_ and clears … **Fix:** Create the fake with the requested type: new smatchet_tests::FakeTrackerClient(trackerType). Optionally also wait for the first session to settle before the id is reused.
- **F44 · #2713 (a5b865df) · `tests/Core/Win32ClipboardAttachments.test.cpp:242`** — The pixels of the PNG that Read() returns are never checked. The case checks only the PNG header and the 2x2 size (lines 227-231). The pixel-equality check re-reads the raw CF_DIBV5 block and decodes both sides with ParseDibHeader/DibToRgba, so it never looks at image.PngBytes. No other test covers EncodePngWic **Fix:** Decode image.PngBytes with WIC to 32bpp RGBA in the test and compare with writtenRgba (move the comparison after writtenRgba is filled).
- **F45 · #2797 (11e178fb) · `tests/ui/attachment_draft_row.test.cpp:490`** — The text half of Paste_ImageAddsAChipTextDoesNot cannot fail. The fake clipboard reports text plus an image, but its Read() returns a default ClipboardReadResult (Kind::None), so StagedAttachments stays empty even when the row wrongly stages the clipboard. **Fix:** Give the text-case fake a real image result (kOnePixelPng) so a wrong route produces a chip, also check that no x##rmp chip appears, put known text on the ImGui clipboard and assert that Summary contains it.

### LOW (152), indexed by file

63 are `userVisible`, marked UV; they stay in this ledger and were not filed as Issues. The problem and fix for each are in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl).

- `Source/Core/include/AttachmentStagingStore.h` — 1 LOW — #2753:95 (F46)
- `Source/Core/include/ExternalUrlPolicyPure.h` — 2 LOW — #2695:88 (F47, UV), #2804:121 (F48, UV)
- `Source/Core/include/LuaScriptConsent.h` — 1 LOW — #2730:170 (F49, UV)
- `Source/Core/src/AdfToMarkdown.cpp` — 1 LOW — #2722:233 (F50, UV)
- `Source/Core/src/AppController_Attachments.cpp` — 1 LOW — #2783:75 (F51, UV)
- `Source/Core/src/AppController_LocalCacheDb.cpp` — 1 LOW — #2779:873 (F52, UV)
- `Source/Core/src/AppController_LuaBindings.cpp` — 1 LOW — #2730:708 (F53, UV)
- `Source/Core/src/AttachmentStagingPure.cpp` — 2 LOW — #2753:121 (F54, UV), #2753:206 (F55, UV)
- `Source/Core/src/AttachmentStagingStore.cpp` — 3 LOW — #2753:454 (F56, UV), #2753:669 (F57, UV), #2753:720 (F58, UV)
- `Source/Core/src/Commands/AppViewCommands.cpp` — 1 LOW — #2781:197 (F59, UV)
- `Source/Core/src/Commands/Builtin/BuiltinCommands_Config.cpp` — 1 LOW — #2803:206 (F60, UV)
- `Source/Core/src/Commands/CommandPaletteUi.cpp` — 1 LOW — #2665:735 (F61, UV)
- `Source/Core/src/Commands/ViewCommands.cpp` — 1 LOW — #2742:330 (F62, UV)
- `Source/Core/src/Config/KeybindingsConfig.cpp` — 2 LOW — #2741:295 (F63, UV), #2777:416 (F64)
- `Source/Core/src/KnownJiraProjects.cpp` — 1 LOW — #2719:109 (F65, UV)
- `Source/Core/src/PendingActionPolicyPure.cpp` — 1 LOW — #2779:89 (F66, UV)
- `Source/Core/src/Persistence/CONTEXT.md` — 1 LOW — #2753:49 (F67)
- `Source/Core/src/SmatchetGridFieldEditPipeline.cpp` — 1 LOW — #2751:1308 (F68, UV)
- `Source/Core/src/SmatchetLocalization.cpp` — 1 LOW — #2797:976 (F69, UV)
- `Source/Core/src/SubprocessCapture.cpp` — 1 LOW — #2709:718 (F70)
- `Source/Core/src/Sync/OfflineQueueService.cpp` — 1 LOW — #2779:1467 (F71, UV)
- `Source/Core/src/Sync/PendingActionQueueService.cpp` — 2 LOW — #2779:415 (F72, UV), #2779:459 (F73, UV)
- `Source/Core/src/Tracker/JiraIssueMutation.cpp` — 4 LOW — #2710:619 (F74, UV), #2710:678 (F75, UV), #2710:704 (F76), #2710:735 (F77, UV)
- `Source/Core/src/Tracker/JiraLinkGesturePure.cpp` — 2 LOW — #2719:104 (F78, UV), #2719:609 (F79, UV)
- `Source/Core/src/Tracker/TrackerFieldValueParser_Changelog.cpp` — 1 LOW — #2662:173 (F80, UV)
- `Source/Core/src/Tracker/TrackerHttpUtils.cpp` — 1 LOW — #2710:429 (F81, UV)
- `Source/Core/src/Ui/AGENTS.md` — 2 LOW — #2778:66 (F82), #2710:87 (F83)
- `Source/Core/src/Ui/AnnotateAnalysisUi_Preferences.cpp` — 4 LOW — #2726:99 (F84, UV), #2726:110 (F85, UV), #2726:117 (F86, UV), #2726:141 (F87, UV)
- `Source/Core/src/Ui/ExternalUrlOpen.cpp` — 2 LOW — #2804:113 (F88, UV), #2804:117 (F89, UV)
- `Source/Core/src/Ui/SmatchetActiveProjectGridTable.cpp` — 1 LOW — #2777:647 (F90, UV)
- `Source/Core/src/Ui/SmatchetAttachmentChips.cpp` — 1 LOW — #2797:236 (F91, UV)
- `Source/Core/src/Ui/SmatchetAutocompleteUi.cpp` — 1 LOW — #2838:706 (F92, UV)
- `Source/Core/src/Ui/SmatchetCommentsModalUi.cpp` — 1 LOW — #2791:657 (F93, UV)
- `Source/Core/src/Ui/SmatchetComposerAssist.cpp` — 1 LOW — #2782:220 (F94, UV)
- `Source/Core/src/Ui/SmatchetGridPaneWindows.cpp` — 1 LOW — #2719:297 (F95, UV)
- `Source/Core/src/Ui/SmatchetHotkeyCapture.cpp` — 1 LOW — #2681:366 (F96, UV)
- `Source/Core/src/Ui/SmatchetLinkGestureUi.cpp` — 2 LOW — #2719:720 (F97, UV), #2719:859 (F98, UV)
- `Source/Core/src/Ui/SmatchetNewIssueDraftUi.cpp` — 2 LOW — #2838:1062 (F99, UV), #2797:1132 (F100, UV)
- `Source/Core/src/Ui/SmatchetPreferencesUi.cpp` — 2 LOW — #2681:1397 (F101, UV), #2725:1499 (F102, UV)
- `Source/Core/src/Ui/SmatchetPreferencesUi_Shell.cpp` — 1 LOW — #2719:324 (F103, UV)
- `Source/Core/src/Ui/SmatchetUI_MainMenu.cpp` — 2 LOW — #2781:331 (F104, UV), #2742:1029 (F105, UV)
- `Source/Core/src/Win32FileDropTarget.cpp` — 2 LOW — #2738:161 (F106, UV), #2756:209 (F107, UV)
- `Source/Mobile/AndroidApp/app/build.gradle` — 1 LOW — #2705:76 (F108)
- `Source/Plugins/LuaConsole/LuaAutocompletePure.h` — 1 LOW — #2688:176 (F109, UV)
- `Source/Plugins/Whisper/WhisperPreferencesPage.cpp` — 4 LOW — #2741:294 (F110, UV), #2741:295 (F111, UV), #2741:295 (F112, UV), #2741:339 (F113, UV)
- `Source/Standalone/main.cpp` — 1 LOW — #2797:121 (F114, UV)
- `Source/UnrealPlugins/SmatchetImGuiPlugin/Source/SmatchetImGuiPlugin/Private/SmatchetImGuiPluginModule.cpp` — 1 LOW — #2695:67 (F115, UV)
- `docs/adr/0027-attachments-staged-by-copy.md` — 1 LOW — #2753:14 (F116)
- `docs/audits/INPUT_UX_AUDIT.md` — 1 LOW — #2737:1729 (F117)
- `docs/guides/bulk-edit.md` — 1 LOW — #2707:59 (F118)
- `docs/plans/active/cr-gate-v1-findings-layout.md` — 1 LOW — #2635:5 (F119)
- `docs/plans/active/duration-parser-unification.md` — 1 LOW — #2662:58 (F120)
- `docs/plans/active/external-link-scheme-guard.md` — 3 LOW — #2695:5 (F121), #2695:60 (F122), #2695:61 (F123)
- `docs/plans/active/input-ux-w3-attachments-drop-paste.md` — 1 LOW — #2797:480 (F124)
- `docs/plans/active/tab-keys-wave.md` — 5 LOW — #2767:5 (F125), #2767:57 (F126, UV), #2767:87 (F127), #2767:124 (F128), #2767:152 (F129)
- `docs/plans/active/testing-surface-roadmap.md` — 1 LOW — #2718:12 (F130)
- `docs/plans/shipped/autonomy-mode.md` — 1 LOW — #2748:180 (F131)
- `docs/plans/shipped/input-ux-w3-description-templates.md` — 1 LOW — #2722:82 (F132)
- `docs/plans/shipped/input-ux-w4-keyboard-remainders.md` — 1 LOW — #2777:134 (F133)
- `docs/plans/shipped/shortcut-fixed-keys-help.md` — 1 LOW — #2792:11 (F134)
- `docs/self-improvement/categories/applied.md` — 1 LOW — #2822:596 (F135)
- `docs/self-improvement/categories/debt/2026-12-06-input-ux-audit-ownerless-remainders.md` — 1 LOW — #2686:38 (F136)
- `docs/self-improvement/categories/debt/2026-12-11-ole-drop-getdata-async.md` — 1 LOW — #2738:32 (F137)
- `docs/self-improvement/categories/debt/2026-12-16-composer-bold-italic-shortcuts.md` — 1 LOW — #2782:4 (F138)
- `docs/self-improvement/categories/test/2026-12-11-new-issue-row-composer-has-no-bucket-e-case.md` — 1 LOW — #2791:10 (F139)
- `docs/self-improvement/categories/tooling/2026-12-14-tab-keys-test-gaps.md` — 1 LOW — #2800:13 (F140)
- `docs/self-improvement/postmortems.md` — 2 LOW — #2677:111 (F141), #2822:485 (F142)
- `docs/work/DEFERRED.md` — 1 LOW — #2772:23 (F143)
- `project.config.json` — 1 LOW — #2736:115 (F144)
- `scripts/dev/perf-scenario-map.json` — 1 LOW — #2731:68 (F145)
- `scripts/dev/test-android-gradle-cache-drift.sh` — 1 LOW — #2705:102 (F146)
- `scripts/dev/test-command-contract.sh` — 1 LOW — #2798:56 (F147)
- `scripts/dev/test-first-run-fresh-profile.sh` — 1 LOW — #2730:67 (F148)
- `scripts/dev/test-screenshot-diff.sh` — 1 LOW — #2708:303 (F149)
- `scripts/dev/test-ui-shortcut-capture.sh` — 1 LOW — #2776:37 (F150)
- `scripts/git-hooks/pre-push` — 1 LOW — #2759:214 (F151)
- `tests/Commands/ConfigSetLiveUi.posix.test.cpp` — 1 LOW — #2775:86 (F152)
- `tests/Core/AppControllerFieldCatalog.posix.test.cpp` — 1 LOW — #2667:2356 (F153)
- `tests/Core/AttachmentStagingPure.test.cpp` — 2 LOW — #2753:25 (F154), #2753:209 (F155)
- `tests/Core/AttachmentStagingStore.test.cpp` — 2 LOW — #2753:88 (F156), #2753:218 (F157)
- `tests/Core/ChildProcessSpawn.test.cpp` — 1 LOW — #2709:276 (F158)
- `tests/Core/ConfigMigration.test.cpp` — 1 LOW — #2781:1823 (F159)
- `tests/Core/ConfigSaveConcurrency.test.cpp` — 1 LOW — #2815:1538 (F160)
- `tests/Core/GridPastePure.test.cpp` — 1 LOW — #2746:361 (F161)
- `tests/Core/JiraAttachmentHttp.test.cpp` — 1 LOW — #2710:132 (F162)
- `tests/Core/JiraLinkGesturePure.test.cpp` — 2 LOW — #2719:668 (F163), #2719:865 (F164)
- `tests/Core/KeybindingsConfig.test.cpp` — 1 LOW — #2792:847 (F165)
- `tests/Core/KnownJiraProjects.test.cpp` — 1 LOW — #2719:344 (F166)
- `tests/Core/KnownJiraProjectsLocalCache.posix.test.cpp` — 1 LOW — #2719:110 (F167)
- `tests/Core/OfflineQueueServiceRuntime.test.cpp` — 1 LOW — #2783:1963 (F168)
- `tests/Core/PendingActionQueueService.test.cpp` — 1 LOW — #2783:980 (F169)
- `tests/Core/TrackerDateTimePure.test.cpp` — 2 LOW — #2746:632 (F170), #2746:730 (F171)
- `tests/Core/ViewsAddOrFindInBucket.test.cpp` — 1 LOW — #2719:202 (F172)
- `tests/Core/Win32ClipboardAttachments.test.cpp` — 2 LOW — #2713:184 (F173), #2713:220 (F174)
- `tests/Core/Win32FileDropTarget.test.cpp` — 2 LOW — #2738:352 (F175), #2756:568 (F176)
- `tests/bats/bucket_e_attempt_bound.bats` — 1 LOW — #2708:224 (F177)
- `tests/bats/coverage_changed_lines.bats` — 2 LOW — #2736:33 (F178), #2736:42 (F179)
- `tests/fuzz/corpus/jira_link_gesture/bare_key_known` — 1 LOW — #2719:1 (F180)
- `tests/fuzz/corpus/jira_link_gesture/hostile_hosts` — 1 LOW — #2719:1 (F181)
- `tests/fuzz/fuzz_dropped_text.cpp` — 1 LOW — #2719:51 (F182)
- `tests/fuzz/fuzz_jira_link_gesture.cpp` — 1 LOW — #2719:177 (F183)
- `tests/support/RequestedDomainLog.h` — 1 LOW — #2719:4 (F184)
- `tests/ui/attachment_draft_row.test.cpp` — 1 LOW — #2797:867 (F185)
- `tests/ui/bulk_field_edit.test.cpp` — 3 LOW — #2693:919 (F186), #2746:1871 (F187), #2746:1951 (F188)
- `tests/ui/command_palette_inline_typing.test.cpp` — 1 LOW — #2742:392 (F189)
- `tests/ui/global_action_keys.test.cpp` — 2 LOW — #2781:350 (F190), #2781:350 (F191)
- `tests/ui/grid_spreadsheet_keys.test.cpp` — 1 LOW — #2760:1801 (F192)
- `tests/ui/jira_link_gesture.test.cpp` — 2 LOW — #2719:815 (F193), #2719:1169 (F194)
- `tests/ui/mcp_live_http_auth.test.cpp` — 1 LOW — #2775:145 (F195)
- `tests/ui/tracker_first_run_setup.test.cpp` — 1 LOW — #2681:1335 (F196)
- `tests/ui/views_editor_header.test.cpp` — 1 LOW — #2781:917 (F197)

### Open list — one row per PR with an open finding

**STILL OPEN (NOT DONE) — Batch 33, alive at develop `bd670e901` on 2026-12-23:**
- **#2635** — F35, F119
- **#2662** — F3, F11, F19, F40, F80, F120
- **#2665** — F61
- **#2667** — F4, F153
- **#2677** — F141
- **#2681** — F96, F101, F196
- **#2686** — F136
- **#2688** — F109
- **#2693** — F186
- **#2695** — F31, F38, F47, F115, F121, F122, F123
- **#2705** — F108, F146
- **#2707** — F118
- **#2708** — F42, F149, F177
- **#2709** — F17, F70, F158
- **#2710** — F22, F74, F75, F76, F77, F81, F83, F162
- **#2713** — F18, F44, F173, F174
- **#2718** — F130
- **#2719** — F43, F65, F78, F79, F95, F97, F98, F103, F163, F164, F166, F167, F172, F180, F181, F182, F183, F184, F193, F194
- **#2721** — F37
- **#2722** — F50, F132
- **#2725** — F25, F102
- **#2726** — F84, F85, F86, F87
- **#2730** — F1, F16, F20, F49, F53, F148
- **#2731** — F145
- **#2736** — F144, F178, F179
- **#2737** — F117
- **#2738** — F39, F106, F137, F175
- **#2740** — F6
- **#2741** — F27, F63, F110, F111, F112, F113
- **#2742** — F62, F105, F189
- **#2745** — F36
- **#2746** — F161, F170, F171, F187, F188
- **#2748** — F131
- **#2751** — F13, F21, F23, F24, F32, F68
- **#2753** — F46, F54, F55, F56, F57, F58, F67, F116, F154, F155, F156, F157
- **#2756** — F107, F176
- **#2759** — F151
- **#2760** — F26, F192
- **#2767** — F7, F29, F125, F126, F127, F128, F129
- **#2772** — F143
- **#2775** — F2, F30, F152, F195
- **#2776** — F150
- **#2777** — F64, F90, F133
- **#2778** — F34, F82
- **#2779** — F10, F14, F52, F66, F71, F72, F73
- **#2781** — F33, F59, F104, F159, F190, F191, F197
- **#2782** — F9, F94, F138
- **#2783** — F51, F168, F169
- **#2791** — F93, F139
- **#2792** — F134, F165
- **#2797** — F8, F45, F69, F91, F100, F114, F124, F185
- **#2798** — F147
- **#2800** — F140
- **#2803** — F60
- **#2804** — F5, F48, F88, F89
- **#2811** — F28
- **#2814** — F15
- **#2815** — F160
- **#2822** — F41, F135, F142
- **#2838** — F12, F92, F99

**Clean (34, surviving lines read in full, no finding kept):** #2648, #2663, #2678, #2682, #2690, #2691, #2692, #2699, #2701, #2706, #2714, #2724, #2727, #2728, #2729, #2732, #2739, #2743, #2762, #2765, #2769, #2774, #2784, #2785, #2786, #2787, #2788, #2790, #2807, #2809, #2812, #2833, #2834, #2836.

**No review surface (32):** #2656, #2679, #2680, #2683, #2684, #2685, #2689, #2694, #2696, #2704, #2712, #2715, #2716, #2720, #2735, #2744, #2747, #2749, #2750, #2754, #2757, #2766, #2768, #2771, #2773, #2780, #2789, #2793, #2794, #2795, #2799, #2845 — data rows, generated tables or submodule-pointer bumps only.

**Fully superseded (7):** #2585, #2687, #2711, #2723, #2752, #2755, #2763.

## Reconcile (2026-12-11) — NOT a batch; the frontier is unchanged

**Reconcile.** `historical-review-ledger-reconcile.sh --reconcile` (develop at `bafdbbdaf`) read 67 open
rows (one per PR) and marked 2 likely superseded: #2461 (F72) and #2465 (F76, F77). Both are false positives. Each
plan moved from `docs/plans/active/` to `docs/plans/shipped/` when it shipped, so the script finds no
surviving line at the old path. The cited lines are still there in the shipped copies:
`docs/plans/shipped/input-ux-w3-grid-spreadsheet.md:17` (line 16 at #2461's merge) still calls #2439 open (it merged 2026-11-21), and the
#2465 lines 288 and 481 (the `AppController.h` pins and the lowercase `"plane"` key note) each match
exactly one line of `docs/plans/shipped/input-ux-w3-filter-without-jql.md` (now 289 and 482). All three stay open. Every
one of the 67 rows also carries the `closed-issue/develop mention` dedup hint, because the batch commit
that recorded each finding put `#<pr>` on develop; the hint does not separate anything here.

**Probe gap.** The supersession probe follows the cited path only, not a plan archive move. A plan
finding whose plan shipped reads as superseded until someone opens the shipped copy. Filed as
[`categories/tooling/2026-12-11-historical-review-reconcile-misreads-plan-archive-moves.md`](categories/applied.md).

**Live open findings.** No row dropped; 67 open rows remain, the same rows the 2026-12-06 reconcile and Batch 32 left open. The next sweep resumes after Batch 32.

## Batch 32 — #2655–#2676 + late #2627, #2631, #2642, #2643 (19-unit sweep, 2026-12-08) — 0 fixed, 1 open

Coverage: **19 PRs as 19 units — 14 reviewed (1 with findings, 13 clean), 5 with no review surface, 0 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 0 HIGH, 0 MEDIUM, 1 LOW** (1 finding, 0 `userVisible`, so no Issues filed). **The frontier is now #1–#2676 contiguous for PRs merged when the work-list was cut (2026-12-08, develop at `eb1027e66`); the next sweep resumes from #2677, plus #2585, #2635, #2648, #2656, #2662, #2663, #2665 and #2667 (open below the frontier at the cut).**

**Range.** Work-list computed by `historical-review-worklist.sh --range 2655 2690 --json` against the GitHub merged list: *{authoritative: 15, scraped: 15, missed: [], covered: 15, units: 15}*, plus four of the seven PRs Batch 31 carried forward, each merged since and added as its own `--range N N` unit (1/1 covered each): #2627, #2631, #2642 and #2643. #2585, #2635 and #2648 are still open and carry forward again, joined by #2656, #2662, #2663, #2665 and #2667, which were open below the highest merged PR (#2676) at the cut. #2661 and #2671 are Issues, not PRs. No merge-commit PRs, so no constituent expansion. Five units had nothing to review: #2643, a submodule-pointer bump with no surviving lines, and #2664, #2668, #2669 and #2676, whose only surviving lines are `merge-snapshots.jsonl` data rows.

**Method.** The 14 remaining digests (`historical-review-survivors.sh --pr <N> --against origin/develop --context 3`) were split along file boundaries into 28 chunks of at most 25 KB (#2655 and #2672 into four, #2627, #2660 and #2670 into three, #2631 and #2657 into two). A three-stage workflow ran against a worktree at develop `eb1027e66`, every agent pinned to opus: a review of each chunk, an adversarial verify of every finding against HEAD (confirm, adjust or refute), and two more skeptics on each CRITICAL or HIGH (none this batch). 28 of 28 chunks returned (29 agents, about 2.3M tokens). The verify stage confirmed the one raw finding, and F1 was also read by hand at the baseline. The review prompt named the Issues already filed (#2600–#2607, #2641, #2646, #2649–#2652) and asked each reviewer to check that a PR claiming to fix one fixes it fully; #2631 (#2600, #2601), #2642 (#2604), #2658 (#2649), #2672 (#2641) and #2675 (#2607) came back clean. Develop did not move during the run.

> **Young-slice caveat.** The range spans merges 0 to 2 days old, so nearly every introduced line is alive.

**Headlines.** A clean slice for product code: the config-save hardening (#2655, #2672), the conflict-resolver focus fix (#2657), the facet-chip refusal fix (#2658), the Jira site-switch re-sync (#2659), the input-UX clean-up round (#2660) and the Bucket-E envelope flush (#2627) all came back clean. The one finding is a test-strength gap in the #2641 regression test (F1).

### Internal debt — LOW (1), indexed by file

All `userVisible: false`. The full text is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl) (`batch: batch-32`, keyed by `pr` + `file` + `line`, with a `disposition` field and the verifier's evidence in `verify`).

- `tests/Core/ConfigSaveConcurrency.test.cpp` — 1 LOW — #2672:826 (F1): the "one notice per episode, not per retry" check runs about 5 ms after the first failure, before the first retry at 20 ms, so a per-retry notice regression would still pass. **Fix:** wait past the retry schedule before the `CHECK_FALSE`.

### Open list — one row per PR with an open finding

**STILL OPEN (NOT DONE) — Batch 32, alive at develop `eb1027e66` on 2026-12-08:**
- **#2672** — F1

**Clean (13, surviving lines read in full, no finding kept):** #2627, #2631, #2642, #2655, #2657, #2658, #2659, #2660, #2666, #2670, #2673, #2674, #2675.

**No review surface (5):** #2643 — submodule-pointer bump, no surviving lines; #2664, #2668, #2669, #2676 — data rows only.

**Fully superseded (0).**

## Batch 31 — #2640–#2654 (6-unit sweep, 2026-12-06) — clean, 0 open

Coverage: **6 PRs as 6 units — 3 reviewed (0 with findings, 3 clean), 3 with no review surface, 0 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 0 HIGH, 0 MEDIUM, 0 LOW** (0 findings, 0 `userVisible`, so no Issues filed and no rows added to [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl)). **The frontier is now #1–#2654 contiguous for PRs merged when the work-list was cut (2026-12-06, develop at `176bc59b0`); the next sweep resumes from #2655, plus #2585, #2627, #2631, #2635, #2642, #2643 and #2648 (open below the frontier at the cut).**

**Range.** Work-list computed by `historical-review-worklist.sh --range 2640 2660 --json` against the GitHub merged list: *{authoritative: 6, scraped: 6, missed: [], covered: 6, units: 6}* — #2640, #2644, #2645, #2647, #2653, #2654. None of the four PRs Batch 30 carried forward (#2585, #2627, #2631, #2635) had merged, so all four carry forward again, joined by #2642, #2643 and #2648, which were open below the highest merged PR (#2654) at the cut. #2641, #2646 and #2649–#2652 are Issues, not PRs. No merge-commit PRs, so no constituent expansion. Three units had nothing to review: #2640, whose only surviving lines are rows of the generated `_plan-locks.generated.md` table, and #2644 and #2654, whose only surviving lines are `merge-snapshots.jsonl` data rows.

**Method.** The 3 remaining digests (`historical-review-survivors.sh --pr <N> --against origin/develop --context 3`) were split along file boundaries into 5 chunks (#2647 and #2653 each into their `.md` and `.jsonl` parts; #2645 whole). A three-stage workflow ran against a worktree at develop `176bc59b0`: an opus review of each chunk, an opus adversarial verify of every finding against HEAD, and two more skeptics on each CRITICAL or HIGH. 5 of 5 chunks returned (5 agents, about 0.37M tokens) with no raw findings, so the verify and skeptic stages had nothing to check. The `.jsonl` reviewer parsed every surviving row of #2647 and checked each disposition against HEAD. Develop did not move during the run.

> **Young-slice caveat.** The range spans merges from the same day, so every introduced line is alive.

**Headlines.** A quiet slice: one product PR (#2645, the cache-unavailable hints that name the real Preferences page, with its localization rows and test) and two ledger PRs (#2647, the reconcile, and #2653, Batch 30). All three are clean. Issues #2600–#2607, #2641 and #2649–#2652 from earlier batches stay as filed; nothing here duplicates or reopens them.

### Open list — one row per PR with an open finding

**None.**

**Clean (3, surviving lines read in full, no finding kept):** #2645, #2647, #2653.

**No review surface (3):** #2640 — generated plan-lock table rows only; #2644, #2654 — data rows only.

**Fully superseded (0).**

## Batch 30 — #2599–#2639 + late #2575, #2589 (31-unit sweep, 2026-12-06) — 0 fixed, 8 open

Coverage: **31 PRs as 31 units — 24 reviewed (6 with findings, 18 clean), 7 with no review surface, 0 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 0 HIGH, 1 MEDIUM, 7 LOW** (8 findings, 4 `userVisible`). The 4 `userVisible` findings were filed as Issues #2649–#2652 (ADR-0014), each named on its row below. **The frontier is now #1–#2639 contiguous for PRs merged when the work-list was cut (2026-12-06, develop at `770d14e4e`); the next sweep resumes from #2640, plus #2585, #2627, #2631 and #2635 (open below the frontier at the cut).**

**Range.** Work-list computed by `historical-review-worklist.sh --range 2599 2640 --json` against the GitHub merged list: *{authoritative: 29, scraped: 29, missed: [], covered: 29, units: 29}*, plus two of the three PRs Batch 29 carried forward: #2575 and #2589, both merged since. #2585 (a github-actions bump) is still open and carries forward again. No merge-commit PRs, so no constituent expansion. The highest merged PR at the cut was #2639. Seven units had nothing to review: three whose only surviving lines are rows of the generated `_plan-locks.generated.md` table (#2575, #2614, #2632) and four whose only surviving lines are `merge-snapshots.jsonl` data rows (#2609, #2634, #2637, #2638).

**Method.** The 24 remaining digests (`historical-review-survivors.sh --pr <N> --against origin/develop --context 3`) were split along file and hunk boundaries into 27 chunks (#2608 into three, #2639 into two; one #2608 chunk is a single 80 KB hunk). A three-stage workflow ran at five live agents against a worktree at develop `770d14e4e`: an opus review of each chunk, an opus adversarial verify of every finding against HEAD (confirm, adjust or refute), and two more skeptics on each CRITICAL or HIGH (none this batch). 27 of 27 chunks returned (35 agents, about 2.8M tokens). Of 8 raw findings the verify stage refuted none and adjusted one (F8: wording only). F1 and F4 were also read by hand at the baseline. During the run develop moved by one merge, #2644, a `merge-snapshots.jsonl` row that touches no cited file.

> **Young-slice caveat.** The range spans merges 0 to 2 days old, so nearly every introduced line is alive.

**Headlines.** The W3 filter work (#2618, #2629, #2636, #2639) carries all four product findings: a facet chip applied from an empty search box never shows the tracker's refusal, because the empty box drops the reject watch the chip just armed (F1); no value suggestions after `was not in` (F4); chip labels that keep the old language after a language switch (F6); and a picker that scans every loaded row with a linear duplicate check on the UI thread (F7). The internal LOWs are a stale backlog entry for a flake already fixed (F2), a log line and leaf doc that say "every frame" for a 250 ms retry (F3), and two small per-frame string allocations in grid header draw code (F5, F8).

### Actionable set — every `userVisible` finding (4)

Problem and fix, shortened. The full text of all 8 is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl) (`batch: batch-30`, keyed by `pr` + `file` + `line`, with a `disposition` field and the verifier's evidence in `verify`).

**MEDIUM (1)**
- **F1 · #2618 (5b19cc6d) · `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp:328`** · **userVisible** — `PollGridSearchRejectWatch` drops an armed reject watch whenever the search box is empty. Facet chips never write the box, yet `applyGridFacetEdit` arms the watch after a chip apply, so the next frame disarms it and a chip query the tracker refuses shows no reason. **Fix:** clear on an empty box only when Esc or Clear emptied it (or only for typed watches); add a test for a refused chip apply. → **Issue #2649 (P2).**

**LOW (3)**
- F4 · #2629 (60f33d00) · `Source/Core/include/Ui/GridSearchBoxPure.h:170` · **userVisible** — `CaretFollowsFieldAndOperator` knows at most two operator words, so after `status was not in ` it looks for a field named `was` / `status was` and offers no value list. **Fix:** treat `was not in` as three operator words; add a doctest. → **Issue #2650 (P3).**
- F6 · #2639 (770d14e4) · `Source/Core/src/Ui/SmatchetGridFacetChipsUi.cpp:155` · **userVisible** — the facet memo key (view, query, backend, roster size) ignores the language, but the memoized chip labels are localized, so a language switch leaves them in the old language. **Fix:** add a localization generation to the key, or format the localized parts at draw time. → **Issue #2651 (P3).**
- F7 · #2639 (770d14e4) · `Source/Core/include/Ui/GridFacetChipsPure.h:238` · **userVisible** — `AppendCellValues` dedups with a linear `std::find`, called once per loaded row when a picker opens, on the UI thread: O(rows × distinct values). **Fix:** dedup with an `unordered_set` beside the ordered list. → **Issue #2652 (P3).**

### Internal debt — LOW (4), indexed by file

All `userVisible: false`. One row per file; the problem and fix for each are in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl).

- `docs/self-improvement/categories/tooling/2026-12-05-coverage-config-save-stop-drain-flake.md` — 1 LOW — #2621:7 (F2)
- `Source/Core/src/AppController_LocalCacheRebuild.cpp` — 1 LOW — #2628:244 (F3)
- `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp` — 1 LOW — #2636:604 (F5)
- `Source/Core/src/Ui/SmatchetGridFacetChipsUi.cpp` — 1 LOW — #2639:498 (F8)

### Open list — one row per PR with an open finding

**STILL OPEN (NOT DONE) — Batch 30, alive at develop `770d14e4e` on 2026-12-06:**
- **#2618** — F1
- **#2621** — F2
- **#2628** — F3
- **#2629** — F4
- **#2636** — F5
- **#2639** — F6, F7, F8

**Clean (18, surviving lines read in full, no finding kept):** #2589, #2599, #2608, #2610, #2611, #2612, #2613, #2615, #2616, #2617, #2619, #2620, #2622, #2623, #2624, #2625, #2626, #2630.

**No review surface (7):** #2575, #2614, #2632 — generated plan-lock table rows only; #2609, #2634, #2637, #2638 — data rows only.

**Fully superseded (0).**

## Batch 29 — #2493–#2598 + late #2480, #2481, #2485, #2488, #2490 (84-unit sweep, 2026-12-04) — 7 fixed, 39 open

Coverage: **84 PRs as 84 units — 75 reviewed (27 with findings, 48 clean), 5 with no review surface, 4 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 0 HIGH, 7 MEDIUM, 39 LOW** (46 findings, 8 `userVisible`). The 8 `userVisible` findings were filed as Issues #2600–#2607 (ADR-0014), each named on its row below. Three findings were drift in this ledger and are fixed by the PR that records the batch (F7, F8, F9); the other 43 are open. **The frontier is now #1–#2598 contiguous for PRs merged when the work-list was cut (2026-12-04, develop at `e05a33c4a`); the next sweep resumes from #2599, plus #2575, #2585 and #2589 (open below the frontier at the cut).**

**Range.** Work-list computed by `historical-review-worklist.sh --range 2493 2620 --json` against the GitHub merged list: *{authoritative: 79, scraped: 79, missed: [], covered: 79, units: 79}*, plus the five PRs Batch 28 carried forward (#2480, #2481, #2485, #2488, #2490), all merged since. No merge-commit PRs, so no constituent expansion. The highest merged PR at the cut was #2598. Nine units had nothing to review: four submodule-pointer bumps with no surviving lines (#2495, #2522, #2538, #2596), one whose only surviving line is a `merge-snapshots.jsonl` data row (#2597), and four fully superseded (#2497, #2516, #2530, #2534).

**Method.** The 75 remaining digests (`historical-review-survivors.sh <sha> --against origin/develop --context 3`) were split along file and hunk boundaries into 110 chunks of at most 70 KB. A three-stage workflow ran at five lanes against a worktree frozen at develop `e05a33c4a`: an opus review of each chunk, an opus adversarial verify of every finding against HEAD (confirm, adjust or refute), and a second skeptic on each HIGH (none this batch). 110 of 110 chunks returned (151 agents, about 15.0M tokens). Of 52 raw findings the verify stage refuted 6 and adjusted 5, leaving 46. The sweep prompt now states the tier-less plan-path convention (the Batch 28 blind spot), and no finding claimed a tier-less `docs/plans/<slug>.md` path was dead. Every `userVisible` finding and every MEDIUM was also read by hand at the baseline. Develop did not move during the run.

> **Young-slice caveat.** As in Batch 28, the range spans merges 0 to 9 days old, so most digests show nearly every introduced line alive.

**Headlines.** The cache-hardening work (#2546, #2547, #2565) carries most of the product findings: a durable write that publishes after a failed fsync (F18), a legacy import that can strand a locked cache's queued writes (F23), a config read on the UI thread after a save (F28), two LOW cue / text drifts (F20, F25), and a UI-thread join when the cache-open worker cannot start (F21). In the grid, a long rejected value reopens truncated and can be committed cut (F5), and a skipped one-row paste column is dropped silently (F12). One test has a use-after-free (F16). Most of the 35 internal LOWs are doc drift: stale line pins, plans still marked active after shipping, and backlog entries that no longer match the code.

### Actionable set — every `userVisible` finding (8)

Problem and fix, shortened. The full text of all 46 is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl) (`batch: batch-29`, keyed by `pr` + `file` + `line`, with a `disposition` field and the verifier's evidence in `verify`). Plan citations here are tier-less (`docs/plans/<slug>.md`); the jsonl `file` keeps the `active/` or `shipped/` segment, so match a plan row on its slug.

**MEDIUM (4)**
- **F5 · #2494 (62dbf3d0) · `Source/Core/src/TicketFieldEditor.cpp:550`** · **userVisible** — a rejected cell value is seeded back into the 512-byte inline edit buffer with `snprintf` and no length check, and the truncation guard checks the live value, not the seeded one. A rejected value of 512 bytes or more (a long single-cell paste the tracker refused) reopens cut short, possibly mid UTF-8 sequence, and Enter or click-away commits the cut text. **Fix:** skip the seed when it does not fit, or record `RejectedValue` only when it fits. → **Issue #2600 (P2).**
- **F18 · #2546 (1511cb5b) · `Source/Core/src/FileIo.cpp:217`** · **userVisible** — `FileIo` with `Durable` only logs a failed `fsync` / `FlushFileBuffers` and still renames the temp over the destination, breaking the header's "survives a crash" and "any failure leaves `path` as it was" contract. The secret-bearing config uses this path, so a failing disk can replace a good config with one that is not on disk. **Fix:** treat a data-sync failure as a write failure and keep the old file. → **Issue #2601 (P2).**
- **F23 · #2547 (1313841d) · `Source/Core/src/Persistence/LocalCacheLocationMigration.cpp:628`** · **userVisible** — legacy cache import: when every readable candidate fails its copy as corrupt, the loop ends in `FinishUnreadable` and creates an empty target even when another candidate is only locked. The early path borrows the locked file in the same case, and the Persistence invariant says a locked file must never be treated as corrupt; once the empty target exists, that file's queued writes are never imported. **Fix:** borrow `probes.Busy.front()` before the final `FinishUnreadable`. → **Issue #2602 (P2).** **Fixed by #2628 (`b1a4cd670`), #2602 closed; reconcile 2026-12-06.**
- **F28 · #2565 (13bee612) · `Source/Core/src/AppController_LocalCacheDb.cpp:852`** · **userVisible** — `MaybeStartCacheRetentionSweep_` calls `ConfigManager::Load()` on the UI thread with a comment that it is served from cache, but a config save invalidates that cache, so the first due check after a save reads the config (and secrets) from disk on the UI thread. Once a day at most, so MEDIUM. **Fix:** load the config inside the worker. → **Issue #2603 (P2).** **Fixed by #2628 (`b1a4cd670`), #2603 closed; reconcile 2026-12-06.**

**LOW (4)**
- F12 · #2525 (a5224f32) · `Source/Core/src/Ui/SmatchetGridBulkRequest.cpp:70` · **userVisible** — `ApplyColumns` drops the result of `QueueSingleCellFieldEdit`; a one-row paste column that becomes skipped while the bulk-confirm dialog is open (synced to the same value, row left the pane, field went read-only) is dropped with no toast. **Fix:** count the false returns and push `grid.bulk.cells_skipped`. → **Issue #2604 (P3).**
- F20 · #2547 (1313841d) · `Source/Core/include/Sync/CacheRecreatingMessage.h:36` · **userVisible** — the session-only cache message tells the user to look under Preferences "Local data", a tab that is now Preferences > General > Local database. **Fix:** update the fallback text. → **Issue #2605 (P3).**
- F21 · #2547 (1313841d) · `Source/Core/src/AppController_LocalCacheDb.cpp:473` · **userVisible** — adjusted: when the cache-open worker thread cannot be created, the catch joins the pane sync threads on the UI thread, against the function's own "the UI thread never joins them" contract. Only under thread-creation failure. **Fix:** hand the threads to an existing joiner. → **Issue #2606 (P3).** **Fixed by #2628 (`b1a4cd670`), #2606 closed; reconcile 2026-12-06.**
- F25 · #2547 (1313841d) · `Source/Core/src/Ui/SmatchetUI.cpp:604` · **userVisible** — the "Opening the local database" cue timer statics are never reset, so a Preferences Retry is timed from the startup open: shown at once after a fast startup, never after a slow one. **Fix:** reset them when the open ends. → **Issue #2607 (P3).**

### Internal debt — MEDIUM (3)

- F16 · #2539 (4569545b) · `tests/Core/EditMetaCacheConcurrent.test.cpp:134` — use-after-free in the edit-meta race test: `run` takes the body by `const&` and the thread captures it by reference, but `t4` passes a lambda literal, so the thread calls a destroyed temporary `std::function`. **Fix:** name the body or capture it by value.
- F36 · #2573 (88816215) · `docs/plans/whisper-prefs-plugin-surface.md:429` — the Whisper banner's manual "Download + enable" residue says it is tracked in a debt entry that was retired; no live entry tracks it.
- F39 · #2574 (1bf0b968) · `docs/plans/cache-hardening.md:727` — the shipped cache-hardening plan records three human-eyes checks (Recreate confirm text, cache notice / Retry visuals, Preferences repair row) as not run or waived, with no `categories/` follow-up, against `review-checklist.md` § Verification residue.

### Internal debt — LOW (35), indexed by file

All `userVisible: false`. One row per file; the problem and fix for each are in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl). F7, F8 and F9 (this ledger) are fixed by the PR that records the batch.

- `.github/workflows/build-and-test.yml` — 1 LOW — #2554:2894 (F27)
- `docs/CONTEXT.md` — 1 LOW — #2569:93 (F32)
- `docs/guides/bulk-edit.md` — 1 LOW — #2488:76 (F2)
- `docs/perf/MARKER_INVENTORY.md` — 1 LOW — #2573:19 (F34)
- `docs/plans/bulk-edit-rows.md` — 1 LOW — #2523:142 (F11)
- `docs/plans/refactor-quickwins-parser-lua-service.md` — 1 LOW — #2493:28 (F3)
- `docs/plans/whisper-download-consent-live-config.md` — 1 LOW — #2588:5 (F45)
- `docs/plans/cache-hardening-followups.md` — 1 LOW — #2584:7 (F42)
- `docs/plans/cache-hardening.md` — 2 LOW — #2574:685 (F38), #2581:530 (F40)
- `docs/plans/input-ux-w2-text-field.md` — 1 LOW — #2550:256 (F26)
- `docs/plans/input-ux-w3-grid-spreadsheet.md` — 1 LOW — #2525:304 (F13)
- `docs/plans/whisper-prefs-plugin-surface.md` — 1 LOW — #2573:403 (F35)
- `docs/self-improvement/categories/applied.md` — 1 LOW — #2587:311 (F44)
- `docs/self-improvement/categories/tooling/2026-11-29-fan-in-baseline-constant-drift.md` — 2 LOW — #2567:11 (F31), #2586:7 (F43)
- `docs/self-improvement/historical-review-findings-2026-08-16.jsonl` — 1 LOW — #2498:550 (F7)
- `docs/self-improvement/historical-review-findings.md` — 2 LOW — #2498:76 (F8), #2498:101 (F9)
- `Source/Core/include/Interfaces/IAppSync.h` — 1 LOW — #2547:78 (F19)
- `Source/Core/include/Sync/MonitorProbeConfigPure.h` — 1 LOW — #2535:26 (F15)
- `Source/Core/src/Persistence/LocalCacheLocationMigration.cpp` — 1 LOW — #2547:309 (F22)
- `Source/Core/src/Persistence/LocalCacheManager.cpp` — 2 LOW — #2547:218 (F24), #2566:326 (F30)
- `Source/Core/src/SmatchetGridFieldEditPipeline.cpp` — 1 LOW — #2494:187 (F4)
- `Source/Core/src/TicketFieldEditor_Worklog.cpp` — 1 LOW — #2519:891 (F10)
- `Source/Core/src/Ui/SmatchetBulkFieldEditPopup.cpp` — 1 LOW — #2488:361 (F1)
- `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp` — 1 LOW — #2545:74 (F17, fixed by #2599)
- `tests/Commands/TicketCreateOffUiThread.posix.test.cpp` — 1 LOW — #2583:527 (F41)
- `tests/Core/AppControllerCacheRetention.posix.test.cpp` — 1 LOW — #2565:111 (F29)
- `tests/Core/PaneOwnedIdsPayloadPure.test.cpp` — 1 LOW — #2572:81 (F33)
- `tests/Plugins/Whisper/ModelDownloaderConsent.test.cpp` — 1 LOW — #2588:128 (F46)
- `tests/ui/grid_spreadsheet_keys.test.cpp` — 2 LOW — #2494:1055 (F6), #2525:1186 (F14)
- `tests/ui/whisper_setup_banner.test.cpp` — 1 LOW — #2573:139 (F37)

### Reconcile (2026-12-06) — 7 fixed, 39 open

All 43 open Batch 29 findings were re-read against develop `770d14e4e` by a workflow (one opus agent per PR, an opus skeptic on every "fixed" claim). `historical-review-ledger-reconcile.sh --reconcile` flags no row as superseded; every row carries only its usual closed-issue / develop-mention hint, which the workflow checked by hand.

- **Fixed (4).** #2628 (`b1a4cd670`) fixed F21 (Issue #2606: the catch parks the sync threads through `ParkCacheGateSyncThreads_` instead of joining them on the UI thread), F23 (Issue #2602: `FinishWithoutUsableCopy` borrows a locked candidate before creating an empty target) and F28 (Issue #2603: the retention config is read on the worker, after the due check). #2599 (`32fd602ca`) fixed F17: the W3 filter plan records the `ResetForNewText` call under Deviations. The skeptic upheld all four, and F21, F23 and F28 were also read by hand at `770d14e4e`.
- **Still open (39).** F5 and F18 (Issues #2600, #2601) are in open PR #2631; F12 (Issue #2604) is in open PR #2642; F20 and F25 (Issues #2605, #2607) are not yet fixed on develop. The rest are unchanged at their cited lines or moved with the code.

### Open list — one row per PR with an open finding

**STILL OPEN (NOT DONE) — Batch 29, alive at develop `770d14e4e` on 2026-12-06:**
- **#2488** — F1, F2
- **#2493** — F3
- **#2494** — F4, F5, F6
- **#2519** — F10
- **#2523** — F11
- **#2525** — F12, F13, F14
- **#2535** — F15
- **#2539** — F16
- **#2546** — F18
- **#2547** — F19, F20, F22, F24, F25
- **#2550** — F26
- **#2554** — F27
- **#2565** — F29
- **#2566** — F30
- **#2567** — F31
- **#2569** — F32
- **#2572** — F33
- **#2573** — F34, F35, F36, F37
- **#2574** — F38, F39
- **#2581** — F40
- **#2583** — F41
- **#2584** — F42
- **#2586** — F43
- **#2587** — F44
- **#2588** — F45, F46

**Clean (48, surviving lines read in full, no finding kept):** #2480, #2481, #2485, #2490, #2496, #2515, #2517, #2518, #2520, #2521, #2524, #2526, #2527, #2528, #2531, #2532, #2533, #2536, #2537, #2540, #2541, #2542, #2543, #2544, #2548, #2549, #2551, #2552, #2553, #2555, #2556, #2557, #2559, #2561, #2562, #2563, #2564, #2568, #2570, #2571, #2576, #2578, #2579, #2582, #2593, #2594, #2595, #2598.

**No review surface (5):** #2495, #2522, #2538, #2596 — submodule pointer only; #2597 — data row only.

**Fully superseded (4):** #2497, #2516, #2530, #2534.

## Batch 28 — #2368–#2492 (104-unit sweep, 2026-11-25) — 18 fixed, 73 open

Coverage: **104 PRs as 104 units — 85 reviewed (41 with findings, 44 clean), 19 with no review surface, 0 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 2 HIGH, 15 MEDIUM, 74 LOW** (91 findings, 17 `userVisible`). **Nothing is fixed here: this PR records the review, and all 91 are open.** One HIGH is already tracked as open Issue #2446; the other 16 `userVisible` findings were filed on 2026-11-26 as Issues #2499–#2514 (ADR-0014), each named on its row below. **The frontier is now #1–#2492 contiguous for PRs merged when the work-list was cut (2026-11-25, develop at `80d95d134`); the next sweep resumes from #2493, plus #2485, #2488 and #2490 (open at the cut, merged later the same day) and #2480 and #2481 (still open below the frontier).**

**Range.** Work-list computed by `historical-review-worklist.sh --range 2368 2492 --json` against the GitHub merged list: *{authoritative: 104, scraped: 104, missed: [], covered: 104, units: 104}*. No merge-commit PRs, so no constituent expansion. #2244, the PR Batch 27 carried forward, closed without merging and is dropped. Five PRs were open below the new frontier at the cut: #2480, #2481, #2485, #2488 and #2490. Nineteen units have no review surface and no agent read them: 18 whose only surviving lines are `merge-snapshots.jsonl` data rows (#2374, #2382, #2394, #2398, #2403, #2404, #2417, #2418, #2420, #2423, #2426, #2427, #2428, #2429, #2431, #2436, #2479, #2487) and #2378, a submodule-pointer bump the extractor reports as nothing to assess.

**Method.** The 85 remaining digests (`historical-review-survivors.sh <sha> --against origin/develop --context 3`) were split along file and hunk boundaries into 147 chunks of at most 70 KB, because four digests (#2385, #2432, #2433, #2441) are larger than the fleet rules allow one agent to read. A three-stage workflow ran at five lanes: an opus review of each chunk, an opus adversarial verify of every finding against HEAD (confirm, adjust or refute), and a second skeptic on each HIGH. 147 of 147 chunks returned. The run was stopped twice to stay inside the usage limit. The second resume replayed only 11 cached results, so most chunks were reviewed again from scratch; the results recorded here are the last run's (223 agents, about 23.1M tokens). Of 117 raw findings the verify stage refuted 15 and adjusted 14 (seven changed severity: one HIGH to MEDIUM and six MEDIUM to LOW; the other seven changed wording only), and the orchestrator refuted 11 more (below), leaving 91. Both HIGHs and the nine `userVisible` MEDIUMs were also read by hand at the baseline. Develop moved by five merges during the run (to `62dbf3d08`); every cited line in a file those merges touched is still present there.

> **Reviewer blind spot: tier-less plan paths.** Fifteen raw findings called a `docs/plans/<slug>.md` reference a dead path. That form is the required one (`process-rules.md` § Archive on revision: plan references carry no `active/` / `shipped/` segment, and `test-markdown-links.sh` resolves them against any tier). The verify stage refuted four of them and confirmed eleven. A script check showed each of the eleven slugs resolves in exactly one tier, so all eleven were dropped. The sweep prompt does not state the convention and should.
>
> **Young-slice caveat.** The range spans merges 0 to 25 days old, so no unit was fully superseded and most digests show nearly every introduced line alive. The findings are real, but they carry little "survived N later PRs" evidence.

**Headlines.** Wrong-target writes: the Lua "run on selection" action resolves the selection against the unfiltered row order, so with a search active a script runs on other issues (F81); a Jira site switch leaves non-focused panes on the old site's rows while their writes go to the new site (F67, Issue #2446); long-text and worklog drafts are not scoped by tracker, so a kept draft for one site is restored into, and can be saved to, another site's issue with the same key (F47, F48); a pasted non-issue URL can become a parent key (F55). Lifetime: `FindFieldById` hands out a raw pointer into the copy-on-write field catalog (F5), and the Unreal input processor casts the platform application without a type check (F2). Gates and tests: a CI-proof check that passes while its job skips (F59), an eval parser that miscounts findings under sub-headings (F17), a test whose cancel assertions cannot fail (F44). Most of the 68 internal LOWs are doc drift: stale line pins, plans still marked active after shipping, and the ASan-only wording that #2415 made false.

### Actionable set — HIGH + every `userVisible` finding (17)

Problem and fix, shortened. The full problem and fix text of all 91 is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl) (`batch: batch-28`, keyed by `pr` + `file` + `line`, with a `disposition` field). Where a summary below says more than the row's `problem`, the detail comes from the row's `verify` field: the verifier's evidence and, for the two HIGHs, the second skeptic's.

**HIGH (2)**
- **F81 · #2473 (2a1d4b00) · `Source/Plugins/LuaConsole/LuaConsolePlugin.cpp:752`** · **userVisible** — "Run script on selection" maps the selected rows through `focusedPane.cachedSortedIndices`, but the selection holds shown-row indices into `pane.filteredIndices` (`SmatchetActiveProjectGridTable.cpp:1157-1167`). With a grid search active, or hide-parents on, shown row *r* is not `cachedSortedIndices[r]`, so the automation script, which can write to the tracker, runs on issues the user did not select. Example: sorted rows [A, B, C, D], a search that shows only C and D, select the first shown row (C): the script runs on A. The bulk export maps the same rows through `filteredIndices` (`SmatchetBulkTicketsUi.cpp:684-692`). The line dates from #962, but #2473 rewrote it for selection-by-identity and kept the wrong vector. **Fix:** pass `filteredIndices` (falling back to `cachedSortedIndices` only when it is empty), or resolve the ids from `rectSel.KeepIssueIds`; add a case with a search active. Confirmed by the verifier, the second skeptic and a hand read at the baseline. → **Issue #2499 (P1).** **Fixed in #2519, Issue #2499 (reconcile 2026-11-28).**
- **F67 · #2451 (55df9e63) · `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp:1259`** · **userVisible** — `switchActiveJiraSite` re-syncs only the focused pane, and no pane when the focused one is not on Jira. Any other synced Jira pane keeps the previous site's rows with no stale cue, and nothing re-arms its sync on the switch. `JiraClient` is stateless and reads the host from `ConfigManager::Load()` on every request, and no live-send path compares the pane's site key with the active site, so a write issued from that pane goes to the newly active site: a wrong-site mutation when the same issue key exists on both (a sandbox and production pair), a failed write otherwise. The shipped plan (`pane-picker-jira-sites.md`) records it as a known hazard, waived. **Fix:** on a switch re-arm every non-focused Jira context the way `StartRecreateLocalCacheDatabase` does, and hold a live send whose target backend key differs from the active site's. **Already tracked: open Issue #2446 (P1).**

**MEDIUM (9)**
- **F2 · #2370 (4c6be61a) · `Source/UnrealPlugins/SmatchetImGuiPlugin/Source/SmatchetImGuiPlugin/Private/SmatchetImGuiInputProcessor.cpp:74`** · **userVisible** — Unreal host: `GetSlateWindowsApplication()` `static_cast`s Slate's platform application to `FWindowsApplication*` with no type check. A plugin in the host project that replaces the platform application with a wrapper (Pixel Streaming does, through `OverridePlatformApplication`) makes `AddMessageHandler` / `RemoveMessageHandler` run on an object of another type: undefined behaviour. Detach also re-derives the application instead of using the one it registered with, so an override between startup and shutdown leaves the handler registered. **Fix:** cache the application pointer used to register and remove from that same object; do not register when it is not the native Windows application. → **Issue #2500 (P2).** **Fixed in #2541, Issue #2500 (reconcile 2026-12-04).**
- **F5 · #2375 (ffbad7a9) · `Source/Core/src/AppController_CatalogAndFieldEdit.cpp:1232`** · **userVisible** — `AppController::FindFieldById` returns a raw `const TrackerField*` into `*cat.AvailableFields` and releases the lock on return. Under the copy-on-write catalog this PR introduced, a worker swap (`RefreshFieldCatalog`, a snapshot restore) frees the old vector when no other holder exists, so the pointer dangles. Callers dereference it with no snapshot held: `fields.get`, the ticket-mutation commands, `EditMetaCacheService::CanEditFieldImpl`. It is the use-after-free class the PR fixed for `GetAvailableFields`, left open on the sibling accessor. **Fix:** return an aliasing `std::shared_ptr<const TrackerField>` over the snapshot, as `OfflineQueueService::FindCatalogField` does, or copy the field out under the lock. → **Issue #2501 (P2).** **Fixed in #2523, Issue #2501 (reconcile 2026-11-28).**
- **F21 · #2407 (fcafc4be) · `Source/Core/src/Sync/LeftViewReasonPure.cpp:155`** · **userVisible** — Left-view history, the changelog-unavailable fallback: `DiffRowFields` compares only keys present in both maps, and `LastKnownFieldsToJson` drops empty values. For a departure reloaded from storage, an empty-to-set change (the view is `assignee is EMPTY` and the issue gets assigned) reports "no compared field changed". The in-memory paths keep empty values and are not affected for an empty-to-set change. **Fix:** persist the empty values of the fields the query names, and treat a key that is empty in last-known and set in fresh as a change. → **Issue #2502 (P2).** **Fixed in #2519, Issue #2502 (reconcile 2026-11-28).**
- **F45 · #2438 (8866a711) · `Source/Core/src/Ui/SmatchetPreferencesUi_Templates.cpp:456`** · **userVisible** — The comment-template Body editor in Preferences still calls the raw `SmatchetInput::InputTextMultilineStdString`. Esc while typing in it runs ImGui's own revert and throws away the whole edit, against the shared contract (the first Esc leaves the field and keeps the text); Title and ID in the same editor already use `SmatchetInput::Text`. **Fix:** use `SmatchetInput::Multiline` and keep the `.edited` check; add a case that Esc keeps the typed body. → **Issue #2503 (P2).** **Fixed in #2519, Issue #2503 (reconcile 2026-11-28).**
- **F47 · #2439 (673a37ee) · `Source/Core/src/TicketFieldEditor_Modal.cpp:231`** · **userVisible** — The long-text draft scope is `IssueId|FieldId` with no backend key, unlike the comments surface (`CommentsDraftScope(app.FocusedCacheBackendKey(), issueId)`). With two sites that share an issue key, an unsaved edit kept for site A is restored into site B's editor, and Save writes site A's text to site B's issue. A "base changed" cue shows when the seeds differ, but the text is still restored. **Fix:** capture the owning backend key when the editor opens and put it in the scope. → **Issue #2504 (P2).** **Fixed in #2552, Issue #2504 (reconcile 2026-12-04).**
- **F48 · #2439 (673a37ee) · `Source/Core/src/TicketFieldEditor_Worklog.cpp:162`** · **userVisible** — Worklog drafts (time spent, description, remaining) are keyed by issue id alone. Opening the worklog dialog for the same issue key on another tracker restores the other tracker's kept entry, a submit logs that time against the wrong issue, and the erase on success also removes the other site's kept entry. **Fix:** scope the three worklog surfaces by backend key and issue id. → **Issue #2505 (P2).** **Fixed in #2519, Issue #2505 (reconcile 2026-11-28).**
- **F55 · #2441 (3d1ff166) · `Source/Core/src/Tracker/TrackerFieldValueParseExplain.cpp:866`** · **userVisible** — `KeyFromUrl`'s last-resort loop takes the last path segment shaped like KEY-N on any host except Linear, and `ExtractIssueKey` feeds a pasted URL through it into the parent-field write. Pasting a non-issue link such as `https://wiki.acme.com/display/ENG/Release-2` into a parent field sends RELEASE-2 as the parent; if a project with that key exists, the parent changes with no warning. No test pins the generic fallback. **Fix:** run the generic segment scan only for known tracker hosts or path shapes; otherwise return empty so the "no key in this URL" message shows. → **Issue #2506 (P2).** **Fixed in #2519, Issue #2506 (reconcile 2026-11-28).**
- **F63 · #2443 (8cf3bb91) · `Source/Core/src/Config/ConfigManager_Load.cpp:619`** · **userVisible** — `MigrateActionKeysV1` seeds the default rows for `preferences.search.focus`, `view.next` and `view.previous` when the user has no binding for that command, but never checks whether the user already bound that chord to another command. The dispatcher fires every match on a key press, so a user who had Ctrl+PageDown on something else gets both commands after the upgrade. The keybinding editor marks the conflict, but the migration adds it silently; the two sibling migrations use the same command-only guard. **Fix:** when an enabled binding already holds the chord, skip the row or seed it disabled, and log it; add a config-load test. → **Issue #2507 (P2).** **Fixed in #2519, Issue #2507 (reconcile 2026-11-28).**
- **F88 · #2486 (4eed00a0) · `Source/Core/src/Ui/SmatchetQuickCreateIssueUi.cpp:120`** · **userVisible** — Quick Create: on an open that passes its own text, `RestoreQuickCreateDraft` returns before it sets the synced statics. On the first such open after a restart the statics are empty while the store, loaded from `smatchet_drafts.json`, holds a kept summary and description. When the user then edits the summary, the new summary is saved next to the old kept description, and the next plain open restores that mix: an old description can be filed under an unrelated summary. Within one session the statics match the store, so only the cold-start path breaks. **Fix:** in the text-passing branch set the synced statics from the store. → **Issue #2508 (P2).** **Fixed in #2519, Issue #2508 (reconcile 2026-11-28).**

**LOW (6)**
- F20 · #2407 (fcafc4be) · `Source/Core/include/Ui/LeftViewHistoryPure.h:36` · **userVisible** — `MergeDetailFields` keys the merged map by display label, not field id, so two fields that share a label (two Jira custom fields both named "Team") collapse into one row and one value is lost. **Fix:** merge by field id, then project to label and value. → **Issue #2509 (P3).** **Fixed in #2519, Issue #2509 (reconcile 2026-11-28).**
- F38 · #2433 (a109513f) · `Source/Core/src/Ui/SmatchetOfflineQueueUi.cpp:1887` · **userVisible** — the Esc-unsaved hint in the conflict editor says a cancelled resolution "is kept until Smatchet closes"; the draft is in the persistent store and the Cancel toast in the same file says the opposite. **Fix:** reword the hint to match the toast. → **Issue #2510 (P3).** **Fixed in #2519, Issue #2510 (reconcile 2026-11-28).**
- F52 · #2441 (3d1ff166) · `Source/Core/src/Tracker/JqlQueryValidatePure.cpp:165` · **userVisible** — in the field-value dialect (GitHub, Linear and Plane grid search) a trailing comma is a blocking dangling-operator error, so the plain text `is:open crash,` is refused; a trailing `!` or `~` is already exempt for the same reason. **Fix:** treat a trailing comma as plain text there. → **Issue #2511 (P3).** **Fixed in #2519, Issue #2511 (reconcile 2026-11-28).**
- F54 · #2441 (3d1ff166) · `Source/Core/src/Tracker/TrackerFieldValueParseExplain.cpp:534` · **userVisible** — `TryParseNumericDate` accepts a 1-digit year, so `11/20/6`, or a half-typed `11/20/2` committed on Enter, reads as 2006 / 2002; the month-name path rejects the same input. **Fix:** reject a 1-digit and a 3-digit year group. → **Issue #2512 (P3).** **Fixed in #2519, Issue #2512 (reconcile 2026-11-28).**
- F56 · #2441 (3d1ff166) · `Source/Core/src/Ui/SmatchetOfflineQueueUi.cpp:1626` · **userVisible** — `ScalarKindForField` treats a field as a sprint only when its id contains `sprint`; Jira's Sprint is a `customfield_…` id, so a Jira sprint conflict gets the generic hint and rejection text. **Fix:** look the field up in the catalog and use `IsSprintField`. → **Issue #2513 (P3).** **Fixed in #2519, Issue #2513 (reconcile 2026-11-28).**
- F86 · #2483 (1c0d9d6e) · `Source/Core/src/Ui/SmatchetActiveProjectGridKeys.cpp:190` · **userVisible** — a pending key-edit request is overwritten, not extended. When the target column is clipped horizontally the cell draws one frame later, and a second keystroke in that frame replaces the seed, dropping the first typed character. **Fix:** append to the pending seed for the same cell. → **Issue #2514 (P3).** **Fixed in #2552, Issue #2514 (reconcile 2026-12-04).**

### Internal debt — MEDIUM (6)

- F7 · #2385 (d0ea8c79) · `BUILD.md:264` — `BUILD.md` says every Windows ASan lane is ASan only; since #2415 the clang-cl lanes run ASan with fatal UBSan, so a reader triaging one would rule UBSan out. The same drift is at `BUILD.md:82` (F6) and `docs/CONTEXT.md:48` (F9).
- F13 · #2385 (d0ea8c79) · `docs/plans/backlog-pr-roadmap.md:100` — a duplicate PR-14 row says the coverage threshold is still open at 65; the row above it, `project.config.json` and `coverage.yml` all say it shipped in #1854 at 70.
- F17 · #2392 (671aa9c8) · `scripts/dev/agent-eval-run.sh:363` — `parse_heading_findings` ignores heading level. A sub-heading under `## Verified clean` turns its citations into findings on a clean review, and a sub-heading under `## High` drops its bullets to zero findings.
- F44 · #2437 (7c288e6e) · `tests/ui/mobile_views_confirm_modal.test.cpp:214` — the "Enter / Esc cancels: nothing is deleted" checks cannot fail. The target view id does not exist, so a wrong Delete pick and a Cancel end in the same state; only the NavId check pins anything.
- F50 · #2440 (79baaa7a) · `scripts/dev/test-drag-keyboard-equivalent.sh:134` — latent fail-open: the drag-source `git grep` drops stderr and its exit status, and nothing sets a floor on the scanned count. Lowered from HIGH by the verifier: today the earlier guards catch a wrong root and the real tree scans 9 sources.
- F59 · #2442 (be17aec8) · `scripts/dev/plan-ci-proof-check.sh:73` — the proof check maps "Windows + MSVC" to the `code` output only, but the job is also gated on `android_only != 'true'`. An android-only diff prints "will run" and passes while the job skips, the fail-open the script exists to catch.

### Internal debt — LOW (68), indexed by file

All `userVisible: false`. One row per file; the problem and fix for each are in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl).

- `.github/actions/cr-finding-gate/action.yml` — 1 LOW — #2422:1290 (F32)
- `.github/actions/setup-pinned-llvm/action.yml` — 1 LOW — #2415:45 (F30)
- `BUILD.md` — 1 LOW — #2385:82 (F6)
- `CMakePresets.json` — 1 LOW — #2385:202 (F8)
- `docs/audits/INPUT_UX_AUDIT.md` — 2 LOW — #2433:992 (F41), #2433:1004 (F42)
- `docs/CONTEXT.md` — 2 LOW — #2385:48 (F9), #2385:96 (F10)
- `docs/guides/review-checklist.md` — 1 LOW — #2385:62 (F11)
- `docs/perforce/AGENT_FLOWS.md` — 1 LOW — #2385:348 (F12)
- `docs/plans/bulk-edit-rows.md` — 2 LOW — #2432:41 (F34), #2432:141 (F35)
- `docs/plans/clang-cl-ubsan-lanes.md` — 2 LOW — #2400:5 (F19), #2415:83 (F31)
- `docs/plans/delta-sync.md` — 1 LOW — #2372:114 (F3)
- `docs/plans/dx12-backbuffer-readback-screenshot.md` — 1 LOW — #2389:41 (F16)
- `docs/plans/input-ux-w3-attachments-drop-paste.md` — 3 LOW — #2466:14 (F78), #2466:22 (F79), #2466:392 (F80)
- `docs/plans/input-ux-w3-description-templates.md` — 1 LOW — #2464:89 (F75)
- `docs/plans/input-ux-w3-filter-without-jql.md` — 2 LOW — #2465:288 (F76), #2465:481 (F77)
- `docs/plans/input-ux-w3-grid-spreadsheet.md` — 2 LOW — #2461:5 (F71, fixed), #2461:16 (F72)
- `docs/plans/left-view-history-grid.md` — 3 LOW — #2407:5 (F23), #2407:35 (F24), #2407:73 (F25)
- `docs/plans/llm-verifier-sidecar.md` — 1 LOW — #2385:23 (F14)
- `docs/plans/input-ux-w2-action-keys.md` — 1 LOW — #2463:198 (F73, partly fixed by #2625)
- `docs/plans/input-ux-w2-view-delete-undo.md` — 1 LOW — #2477:105 (F85)
- `docs/self-improvement/categories/applied-2026-09.md` — 1 LOW — #2463:20 (F74)
- `docs/self-improvement/categories/debt/2026-10-04-pane-display-value-resolution-uses-focused-backend.md` — 1 LOW — #2484:2 (F87)
- `docs/self-improvement/categories/debt/2026-11-17-dropdown-recents-review-mediums-and-lows.md` — 1 LOW — #2447:18 (F64)
- `docs/self-improvement/categories/debt/2026-11-17-filter-dropdown-cr-second-round-keynav-space-race.md` — 1 LOW — #2447:12 (F65)
- `docs/self-improvement/categories/debt/2026-11-22-drafts-undo-deferred.md` — 1 LOW — #2486:20 (F89)
- `docs/self-improvement/categories/process/2026-08-17-cr-finding-gate-accepts-a-verdict-line-without-a-review.md` — 1 LOW — #2388:130 (F15)
- `docs/self-improvement/categories/process/2026-09-12-plan-lock-out-of-band-waives-the-whole-gate-with-no-disposition-trail.md` — 1 LOW — #2372:60 (F4)
- `docs/self-improvement/categories/tooling/2026-11-04-agent-eval-real-parser-counts-citations.md` — 1 LOW — #2393:7 (F18, fixed by #2626)
- `docs/self-improvement/categories/tooling/2026-11-20-postmortem-owed-flags-an-override-whose-gate-passed-on-the-merged-head.md` — 1 LOW — #2457:33 (F70)
- `docs/self-improvement/postmortems.md` — 2 LOW — #2424:342 (F33), #2491:48 (F91)
- `docs/STRUCTURE.md` — 1 LOW — #2433:41 (F40)
- `scripts/dev/plan-ci-proof-check.sh` — 2 LOW — #2442:48 (F58), #2442:141 (F60)
- `scripts/dev/test-drag-keyboard-equivalent.sh` — 1 LOW — #2440:111 (F49)
- `Source/Core/src/Persistence/IssueTransitionsCacheService.cpp` — 1 LOW — #2410:182 (F28)
- `Source/Core/src/Tracker/TrackerDateTimePure.cpp` — 1 LOW — #2441:166 (F53)
- `Source/Core/src/Tracker/TrackerFieldValueUtils.cpp` — 1 LOW — #2410:80 (F29)
- `Source/Core/src/Ui/SmatchetLeftViewHistoryUi.cpp` — 1 LOW — #2407:156 (F22)
- `Source/Core/src/Ui/SmatchetPreferencesUi_Keybindings.cpp` — 1 LOW — #2433:395 (F39)
- `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp` — 1 LOW — #2451:1258 (F66)
- `tests/bats/agent_eval_run.bats` — 1 LOW — #2408:430 (F27)
- `tests/bats/plan_ci_proof_check.bats` — 2 LOW — #2442:112 (F61), #2442:247 (F62)
- `tests/Core/AppControllerFieldCatalog.posix.test.cpp` — 3 LOW — #2452:1118 (F68), #2452:1303 (F69), #2476:1392 (F84)
- `tests/Core/BulkFieldEditPure.test.cpp` — 1 LOW — #2473:348 (F82)
- `tests/Core/LeftViewHistoryService.test.cpp` — 1 LOW — #2407:108 (F26)
- `tests/Core/OfflineQueueServiceRuntime.test.cpp` — 1 LOW — #2368:1199 (F1)
- `tests/Core/TrackerInputNormalisePure.test.cpp` — 1 LOW — #2441:277 (F57)
- `tests/ui/ai_prefs_autosave_flow.test.cpp` — 1 LOW — #2433:455 (F43)
- `tests/ui/bulk_field_edit.test.cpp` — 1 LOW — #2432:883 (F36)
- `tests/ui/data_dependent_windows_smoke.test.cpp` — 1 LOW — #2486:850 (F90)
- `tests/ui/filter_dropdown.test.cpp` — 1 LOW — #2432:933 (F37)
- `tests/ui/gesture_keys.test.cpp` — 1 LOW — #2440:6 (F51)
- `tests/ui/grid_spreadsheet_keys.test.cpp` — 1 LOW — #2473:417 (F83)
- `tests/ui/tracker_first_run_setup.test.cpp` — 1 LOW — #2438:881 (F46)

### Reconcile (2026-11-28) — 14 fixed, 77 open

Checked against develop `218053ae`. `historical-review-ledger-reconcile.sh` cannot run its probes in a cloud session (they shell out to `gh issue list` / `gh pr view`), so each step was reproduced by hand. Every Batch 28 finding whose cited file changed since `62dbf3d08` was read against develop: does the cited line survive, and does the change address the stated problem.

- **Fixed (14).** #2519 (`3dd0270a`) fixed twelve: F20, F21, F38, F45, F48, F52, F54, F55, F56, F63, F81 and F88. Their Issues (#2499, #2502, #2503, #2505–#2513) are closed as completed, and #2519 touches each cited file. #2523 fixed F5 and closed Issue #2501. #2525 moved `input-ux-w3-grid-spreadsheet.md` to `shipped/` with a `shipped` status, so F71 is fixed. Each row's `disposition` in the jsonl now says `fixed: #<PR>`.
- **Still open, cited file touched (checked).** F47 (Issue #2504) and F86 (Issue #2514) are still open. The draft scope and the pending-seed overwrite are unchanged. F67 (Issue #2446, HIGH) is still open. F60: the cited line moved in #2517, but the script still never moves to the repo top level, so a run from a subdirectory still finds no plan and exits 0. F72 moved with its plan to `shipped/`, and line 16 still calls #2439 open. F89: the entry's header now says the locks were released, but line 20 and line 41 still name the S2 lock as the blocker. F1, F15, F26, F28, F33–F35, F41, F42, F46, F58, F59, F61, F62, F68–F70, F76, F77, F82–F84, F90 and F91: the cited line is unchanged.
- **Still open, cited file untouched.** The other 47 findings.
- **Still unvalidatable here.** F2 (Issue #2500, one of the 47) needs an Unreal host build.

### Reconcile (2026-12-04) — 17 fixed, 74 open

Every one of the 77 findings still open after the 2026-11-28 reconcile was re-read against develop `e05a33c4a` by a workflow (one opus agent per group of eight, and an opus skeptic on every "fixed" claim). 74 are still open; the skeptic agreed with all three fixes.

- **Fixed (3).** #2541 (`83c663008`) fixed F2 (Issue #2500): the pen tracker registers only on the native Windows application and detaches from that same object. #2552 (`aedb2d514`) fixed F47 (Issue #2504, long-text drafts now scoped by tracker site) and F86 (Issue #2514, the pending key-edit seed is extended, not replaced). All three Issues are closed as completed; each row's `disposition` in the jsonl now says `fixed: #<PR>`.
- **Path moves.** #2569 moved `IssueTransitionsCacheService.cpp` under `Source/Core/src/Persistence/`; F28 (and the Batch 26 row for the same file) now cite the new path. Plan citations in this section are written tier-less (`docs/plans/<slug>.md`), per `process-rules.md` § Archive on revision; the jsonl `file` keeps the tier, so match a plan row on its slug.
- **Still open (74).** F67 (Issue #2446, HIGH) is still open. The rest are unchanged at their cited lines or moved with the code.

### Reconcile (2026-12-06) — 18 fixed, 73 open

The 74 open findings were re-read against develop `770d14e4e` by the same workflow as Batch 29's reconcile.

- **Fixed (1).** #2626 (`caf0e6efa`) fixed F18: the agent-eval real-parser entry is archived to `categories/applied.md` with status applied. The skeptic upheld it, and the entry is gone from `categories/tooling/` at `770d14e4e`.
- **Partly fixed (1, still open).** F73: #2625 (`b525e51d0`) shipped the Quick-create hint, and the debt entry now says two items are left. The shipped plan `docs/plans/input-ux-w2-action-keys.md:198` still says the quick-create hint and the fr-FR rows are the only items left; it should name the fr-FR rows and the shortcut-guide row.
- **Still open (73).** F67 (Issue #2446, HIGH) is still open. The rest are unchanged at their cited lines or moved with the code.

### Open list — one row per PR with an open finding

`historical-review-ledger-reconcile.sh` reads only a block whose header starts with `**STILL OPEN`, and probes the first `#PR` of each bullet for supersession. The 2026-10-23 Reconcile note's "the open list is empty" held up to Batch 27; this block is the live open list now. Drop a row when every finding it names is fixed or superseded.

**STILL OPEN (NOT DONE) — Batch 28, alive at develop `770d14e4e` on 2026-12-06:**
- **#2368** — F1
- **#2372** — F3, F4
- **#2385** — F6, F7, F8, F9, F10, F11, F12, F13, F14
- **#2388** — F15
- **#2389** — F16
- **#2392** — F17
- **#2400** — F19
- **#2407** — F22, F23, F24, F25, F26
- **#2408** — F27
- **#2410** — F28, F29
- **#2415** — F30, F31
- **#2422** — F32
- **#2424** — F33
- **#2432** — F34, F35, F36, F37
- **#2433** — F39, F40, F41, F42, F43
- **#2437** — F44
- **#2438** — F46
- **#2440** — F49, F50, F51
- **#2441** — F53, F57
- **#2442** — F58, F59, F60, F61, F62
- **#2447** — F64, F65
- **#2451** — F66, F67
- **#2452** — F68, F69
- **#2457** — F70
- **#2461** — F72
- **#2463** — F73, F74
- **#2464** — F75
- **#2465** — F76, F77
- **#2466** — F78, F79, F80
- **#2473** — F82, F83
- **#2476** — F84
- **#2477** — F85
- **#2484** — F87
- **#2486** — F89, F90
- **#2491** — F91

**Clean (44, surviving lines read in full, no finding kept):** #2371, #2373, #2376, #2377, #2379, #2380, #2381, #2383, #2384, #2386, #2387, #2390, #2391, #2395, #2399, #2401, #2402, #2405, #2406, #2409, #2411, #2412, #2413, #2414, #2416, #2419, #2421, #2425, #2430, #2450, #2454, #2455, #2456, #2462, #2467, #2468, #2469, #2470, #2471, #2472, #2474, #2475, #2482, #2492.

**No review surface (19):** #2374, #2382, #2394, #2398, #2403, #2404, #2417, #2418, #2420, #2423, #2426, #2427, #2428, #2429, #2431, #2436, #2479, #2487 — data rows only; #2378 — submodule pointer only.

**Fully superseded (0).**

## Batch 27 — #2300–#2367 + late #2279, #2291, #2296 (55-unit sweep, 2026-10-31) — all fixed

Coverage: **55 PRs as 55 units — all reviewed (20 with findings, 30 clean), 5 fully superseded, 0 errored after the tooling fix below.** Net: **0 CRITICAL, 0 HIGH, 10 MEDIUM, 40 LOW** (50 findings, 10 `userVisible`). **All 50 are fixed** — 49 in this PR; F38's command path is fixed here and its plan archive landed in #2377. No Issue was filed for the user-visible ones, because they ship fixed here (ADR-0014 Issues track open product bugs). **The frontier is now #1–#2367 contiguous for PRs merged as of 2026-10-31; the next sweep resumes from #2368, plus #2244 (still open below the frontier).**

**Range.** #2300–#2367 merged into develop (52 PRs; the worklist's authoritative and develop-log counts agree), plus the three late merges Batch 26 left open below its frontier: #2279, #2291 and #2296. #2244 is still open and carries forward. All 55 units ran in a workflow fan-out of opus `code-review` agents over `historical-review-survivors.sh` digests. Five were re-run: the four extractor errors (below) and #2331, whose first review covered only part of its digest. #2296 (212 files) and #2331 re-ran as file-aligned digest chunks (9 and 2), and #2321 from a pre-generated digest. Every finding was re-verified against HEAD while fixing it.

**Tooling fix found by this sweep.** `historical-review-survivors.sh` ran `git blame` on every path a PR touched, and `git blame` on a gitlink (the `agent-layer` submodule pointer) exits 128. Under `pipefail` that aborted the whole digest, so #2296, #2321, #2326 and #2367 first came back as errors with nothing reviewed. The extractor now skips a gitlink like a binary path (new bats case; the pre-fix script exits 128 on it, the fixed one 0). It lives in the agent layer, so the fix ships in the layer PR.

**Headlines.** Offline and sync data loss: a children fetch stopped by Jira's page cap still let the walk purge cached descendants (F46); a ticket save queued just before quit was dropped (F11); a roster over the stored cap was cached as a silent prefix (F25); a part-failed cache wipe could pair a new database with the old WAL (F33); malformed ADF attributes threw out of the offline-queue merge (F3, F4). Gates: the coverage gate exempted a rename of a file CMake names (F47), pre-ship's layer-pin check was silent in its most common stale case (F48), and a selftest checked only itself (F44). The rest is doc drift, most of it paths and line pins the #2321 flip moved under `agent-layer/`.

### Fixed — every `userVisible` finding (10), one line each

The full problem and fix text for all 50 is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl) (`batch: batch-27`, keyed by `pr` + `file` + `line`, with a `disposition` field).

- F1 · #2279 (222bcb8f) · `Source/Core/src/Config/ConfigManager_Load.cpp:527` · **userVisible** — the V3 zoom migration re-added a combo to a row the user trimmed to some defaults; it now widens only a row holding the legacy primary alone (new test).
- F3 · #2302 (c81d450d) · `Source/Core/src/Ui/AdfToMarkdown.cpp:172` · **userVisible** — ADF inline media read alt/url/id with `value()`, so a non-string attr threw out of AdfToMarkdown and aborted the offline-queue merge; every inline reader now uses a type-safe `StringField`.
- F4 · #2302 (c81d450d) · `Source/Core/src/Ui/AdfToMarkdown.cpp:138` · **userVisible** — ADF emoji read attrs/shortName/text untyped, the same throw; fixed with the same helper.
- F11 · #2313 (a6f29cca) · `Source/Core/include/AppController.h:1871` · **userVisible** — a ticket save queued just before quit could be dropped (`LaunchBackgroundTask` refuses work once `shuttingDown_` is set); the destructor now flushes `ticketSaves_` first.
- F21 · #2336 (89441de5) · `Source/Core/src/Ui/SmatchetGridUiSupport.cpp:178` · **userVisible** — Copy link on a non-focused split pane built the URL from the focused pane's tracker. (Copy link builds a URL only for the focused pane; a per-pane URL needs per-pane config)
- F22 · #2338 (493df4c4) · `Source/Core/src/Ui/SmatchetFieldViewerModalUi.cpp:112` · **userVisible** — Esc in the field viewer's discard confirm re-opened it instead of keeping the draft.
- F24 · #2341 (07a1fc14) · `Source/Core/include/Ui/P4ClPreview.h:46` · **userVisible** — the P4 shutdown drain had a fixed 130 s cap while the p4 timeout became tunable to 1 h, so exit could hang; the default now follows the live limit.
- F25 · #2341 (07a1fc14) · `Source/Core/include/LookupPayloadsPure.h:31` · **userVisible** — a fetched roster larger than `lookup_max_stored_users` was cached as a silent prefix; it is now not saved (the older full row stays) and a warning is logged.
- F33 · #2346 (ddf92be8) · `Source/Core/src/AppController_LocalCacheDb.cpp:297` · **userVisible** — a part-failed cache wipe could reopen a fresh database next to the old WAL; sidecars are now removed first and the main file last.
- F46 · #2331 (82d9dd79) · `Source/Core/src/Tracker/JiraIssueSearch.cpp:742` · **userVisible** — a children fetch stopped by Jira's page cap reported a complete walk, so cached descendants past the cap could be stale-purged; it now reports truncation and the walk keeps them (new test).

### Fixed — internal MEDIUM (3)

- F6 · #2309 (9cec7839) · `docs/adr/0026-offline-first-quality-pillar.md:44` — ADR-0026 linked the offline-first plan at its pre-archive path.
- F13 · #2315 (7cf82d48) · `docs/self-improvement/categories/tooling/2026-10-05-plan-locks-claim-the-generated-plan-index.md:32` — the plan-lock backlog entry proposed the wrong generated lock-file path.
- F48 · #2321 (07bd2c8d) · `scripts/dev/pre-ship.sh:91` — pre-ship's layer-pin check was silent when the mount never fetched develop's pin; that case now warns (new selftest case).

### Fixed — internal LOW (37), indexed by file

- `.github/workflows/all-checks-green.yml` — 1 LOW — #2296:28 (F43)
- `Source/Core/include/Sync/TicketSyncService.h` — 1 LOW — #2291:99 (F2)
- `Source/Core/include/TrackerRoster.h` — 1 LOW — #2342:15 (F29)
- `Source/Core/include/Ui/SmatchetBottomPanelDrag.h` — 1 LOW — #2339:9 (F23)
- `Source/Core/src/AttachmentAppUpdateService.cpp` — 1 LOW — #2331:439 (F20)
- `Source/Core/src/Privacy/TextRedaction.cpp` — 1 LOW — #2356:377 (F35)
- `Source/Core/src/Ui/AdfToMarkdown.cpp` — 1 LOW — #2302:70 (F5)
- `Source/Core/src/Ui/SmatchetUI.cpp` — 1 LOW — #2296:330 (F40)
- `docs/STRUCTURE.md` — 1 LOW — #2321:13 (F49)
- `docs/high-integrity/offline-calibration.md` — 1 LOW — #2313:84 (F12)
- `docs/plans/backlog-sweep-2026-10.md` — 1 LOW — #2296:191 (F38)
- `docs/plans/active/delta-sync.md` — 4 LOW — #2342:68 (F26), #2342:98 (F27), #2342:88 (F28), #2346:130 (F34)
- `docs/plans/active/jira-oauth-browser-login.md` — 3 LOW — #2344:91 (F30), #2344:116 (F31), #2344:68 (F32)
- `docs/plans/deferred/cursor-vexp-coexistence.md` — 1 LOW — #2321:11 (F50)
- `docs/plans/shipped/dev-onboarding-first-run-quickstart.md` — 1 LOW — #2296:229 (F39)
- `docs/plans/shipped/offline-first.md` — 3 LOW — #2309:3167 (F7), #2309:141 (F8), #2309:3162 (F9)
- `docs/self-improvement/categories/applied.md` — 1 LOW — #2330:259 (F19)
- `docs/self-improvement/categories/infra/2026-10-05-runner-image-toolset-change-reds-a-push-only-lane.md` — 1 LOW — #2312:13 (F10)
- `docs/self-improvement/categories/process/2026-08-18-piping-a-gate-into-tail-masks-its-exit-code.md` — 1 LOW — #2296:52 (F37)
- `docs/self-improvement/categories/process/2026-09-12-plan-lock-out-of-band-waives-the-whole-gate-with-no-disposition-trail.md` — 1 LOW — #2330:26 (F16, fixed)
- `docs/self-improvement/categories/tooling/2026-10-05-plan-locks-claim-the-generated-plan-index.md` — 1 LOW — #2315:13 (F15)
- `docs/self-improvement/postmortems.md` — 2 LOW — #2315:109 (F14), #2330:309 (F17)
- `scripts/dev/coverage-delta-gate.sh` — 1 LOW — #2296:112 (F47)
- `scripts/dev/is-exe-fresh.sh` — 1 LOW — #2296:108 (F45)
- `scripts/dev/verifier-labels.py` — 1 LOW — #2296:5 (F41)
- `tests/agent-eval/code-review/cr-reads-as-empty-user-catalog.json` — 1 LOW — #2296:60 (F42)
- `tests/bats/cr_finding_gate.bats` — 1 LOW — #2296:253 (F44)
- `tools/bug-report-relay/src/index.js` — 1 LOW — #2330:82 (F18)
- `tools/repo-health/facts.json` — 1 LOW — #2364:46 (F36)

## Reconcile (2026-10-23) — NOT a batch; the open list is empty

**Reconcile.** `historical-review-ledger-reconcile.sh --reconcile` reported 18 open findings, 0 likely
superseded, as it did on 2026-08-08. Those 18 rows are not open findings. The script reads every block
whose header starts with `**STILL OPEN`, and the only two such blocks were retained audit-trail copies:
the 2026-06-20 list (superseded by the 2026-07-10 pass) and the 2026-07-10 list (all 7 fixed in #1733,
#1734 and #1736, per "Remediation pass (2026-07-10)"). Spot-checked on develop: the `postmortem-owed.sh`
dedup regex splits slash-joined trailers, `test-theme-syntax-colors.sh` and
`test-ui-views-columns-reorder.sh` carry their zero-assertion guards, and README no longer names the old
build-script path. Both blocks are relabelled "Was open at …", so the parser now finds no open block,
and the 2026-08-08 note that "every open finding stays open" carries a correction.

**Live open findings.** Batch 26 (the newest sweep) lists all of its findings fixed. Older batches keep
their advisory MEDIUM/LOW residue ("verify on demand"), as before. The frontier is unchanged: the next
sweep resumes after Batch 26.

## Batch 26 — #2180–#2299 + late #2164, #2263, #2288 (95-unit sweep, 2026-10-06) — all fixed

Coverage: **84 PRs as 95 units — 91 reviewed (57 with findings, 34 clean), 4 fully superseded, 0 errored.** Net: **0 CRITICAL, 10 HIGH, 43 MEDIUM, 59 LOW** (112 findings, 43 `userVisible`). **109 are fixed. The host fixes ship in three PRs, split because CodeRabbit skips a PR over 100 files: #2331 (core), #2330 (tooling, CI and docs) and this PR (UI and hosts). The fixes in files that the agent-layer flip (#2321) moved into the `agent-layer/` submodule ship in alexandrosk0/the-unwilling-agentic-bunch#5 (marked *layer PR* below). 3 were already fixed on develop: F32 and F33 by #2319, and F84 by the flip itself (the layer repo ships its own `.gitattributes`).** No Issue was filed for the user-visible ones, because they ship fixed in these PRs (ADR-0014 Issues track open product bugs). **The frontier is now #1–#2299 contiguous for PRs merged as of 2026-10-06; the next sweep resumes from #2300, plus the four PRs still open below the frontier (late-merge rule): #2244, #2279, #2291, #2296.**

**Range.** #2180–#2299 merged into develop, plus three late merges below earlier frontiers: #2164 (open at Batch 25), #2263 (open when this sweep started) and #2288. #2151 closed without merging and is dropped. #2198 merged into #2207's branch, so #2207's constituent units cover it. Merge-commit PRs (#2202, #2207) were expanded to one unit per constituent commit. 22 units were reviewed by hand-run review agents and 69 by a workflow fan-out of opus `code-review` agents over `historical-review-survivors.sh` digests. The planned adversarial verify stage produced no verdicts, so each finding was re-verified against HEAD while fixing it.

**Tooling fixes found by this sweep.**
- `historical-review-worklist.sh` now falls back to GitHub's merge-commit oid (`--merge-oids`, else `gh`) for a squash whose subject lacks `(#N)` and for a PR merged into another PR's branch (shared coverage, counted as covered). Without it the range resolved short of 79/79. Selftest fixture D added.
- `archive-backlog-entry.sh` wrote an archived entry through a Windows pipe as cp1252 with CRLF, so an em dash landed in `applied.md` as invalid UTF-8. Its Python now writes UTF-8 with LF; new bats case.
- Both scripts live in the agent layer since #2321, so both ship in the layer PR.

**Code review of the fix diff** (code-review agent, before commit) found no CRITICAL; its HIGH and MEDIUM items are fixed in the same PRs. The Lua splitter save now goes through a new raw-key slot on the config-save worker instead of a locked read-write on the frame; a failed hierarchy hop turns the stale purge off only when the failure is not a definitive tracker refusal (400 / 404), and the hop cap only when refs are really left; the wheel accumulator no longer resets on frames without wheel input; the status combo shows an offline cue for a live list that is no longer fresh; a GitHub 410 is read through its body; the secret-migration Load no longer caches an image the file does not hold; and a wrong-typed view scalar no longer drops the view.

**Headlines.** Offline and sync data loss: a failed hierarchy hop (F42, F44) or a partial user roster (F47, F93) overwrote cached data; the views file could drop every view on one bad width (F54); queued grid edits were dropped on a pane-focus hop (F66) and never pumped on mobile (F14); a comment that was provably never sent stayed ambiguous (F85, F86). Gate and tooling fail-opens: `record-review-verdict.sh` from a subdirectory (F39); the CR finding gate parking a later head in "pending" on an earlier head's `@coderabbitai review` (F21, F22), and a waiver overwritten by an older polling run (F23); the Trusted Signing setup script could never finish (F15, F16).

### Fixed — HIGH + every `userVisible` finding (46), one line each

The full problem, scenario and fix text for all 112 is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl) (`batch: batch-26`, keyed by `pr` + `file` + `line`, with a `disposition` field). `Fn` is the finding id within this batch; `#n` is a PR or Issue.

**HIGH (10)**
- F14 · #2202 (bff43537) · `Source/Core/src/Ui/SmatchetMobileShellUi.cpp:223` · **userVisible** — the mobile host never pumped queued grid field edits, so an edit made on a phone stayed queued until the window went desktop-width. `pumpGridFieldEditsOncePerFrame` now runs from both hosts.
- F15 · #2206 (c2d49fde) · `scripts/publish/setup-trusted-signing-sp.sh:174` — the Trusted Signing setup script read az's three-line TSV reply as one tab-separated row, so it died after creating the app and secret and stranded the secret. It now reads either shape and strips CR; new `setup_trusted_signing_sp.bats` with a stubbed az.
- F32 · #2217 (8f8e1ef8) · `agents/scripts/core/seed-agent-layer-repo.sh:611` — phase 3 of the agent-layer seed staged `seed-paths.txt` inside the clone, so git-filter-repo refused it. Already fixed on develop by #2319 before these PRs. (superseded by #2319)
- F39 · #2221 (4f18e13e) · `agents/scripts/core/record-review-verdict.sh:94` — `record-review-verdict.sh` run from a subdirectory read every diff as not substantive and stamped an unproven verdict. It now cds to the work-tree top; selftest case added. (layer PR)
- F44 · #2225 (4c234aa9) · `Source/Core/src/Sync/TicketSyncService.cpp:1046` · **userVisible** — a failed children fetch left `FullSyncCompleted` true, so the sync purged every cached descendant it had not re-fetched. `MarkHierarchyWalkIncomplete` now clears it (also on hop caps).
- F53 · #2231 (1b85a392) · `Source/Core/src/Ui/SmatchetActiveProjectGridTable.cpp:507` · **userVisible** — the header-drag writeback treated any difference between the rendered order and the view as a drag, so a view with an unrenderable key was rewritten and autosaved every frame. It now acts only on a real visual reorder.
- F54 · #2231 (1b85a392) · `Source/Core/src/Config/ConfigManager_Views.cpp:55` · **userVisible** — a non-number column width in the views file threw out of the v3 loader and dropped that backend's views and every later one. Width/direction are type-checked, sanitized, and each view parses under its own try/catch.
- F59 · #2233 (af3de917) · `Source/Core/src/AppController_PaneContexts.cpp:793` · **userVisible** — `SaveTickets` / `DeleteTicket` ran bare in the change-probe post-back, so a busy SQLite rethrow escaped the dispatcher. Both are caught and logged.
- F66 · #2238 (b3b9cd4b) · `Source/Core/src/Ui/SmatchetUI.cpp:740` · **userVisible** — every cross-backend pane-focus hop dropped every queued grid edit. The backend-switch discard now drops only edits with no pane target.
- F78 · #2273 (0a6dfff0) · `Source/Core/src/Ui/SmatchetUI.cpp:718` · **userVisible** — a cache-site change cleared `fieldCatalogLoading` while the catalog future was in flight, so the next frame launched a second fetch over it. The reset no longer clears the in-flight flags.

**MEDIUM (26)**
- F1 · #2188 (1652176e) · `Source/Core/src/TicketGridFilterPure.cpp:88` · **userVisible** — the grid filter matched hidden stored values (Plane UUIDs, `_smatchet_*` sentinels) and missed the option names the cells show. It skips internal keys and matches through the catalog's id-to-name map.
- F5 · #2196 (1068a07f) · `Source/Core/src/Ui/SmatchetBugReportUi.cpp:196` · **userVisible** — the bug-report consent text said the minidump holds only the crashing thread's stack; it carries every thread's. Text corrected in the dialog, PRIVACY.md, BugReportService, the crash handler and the relay docs.
- F10 · #2202 (b1d18043) · `Source/Core/src/Ui/SmatchetGridSearchUi.cpp:45` · **userVisible** — jump-to-ticket compared keys case-sensitively although the classifier accepts a lowercase key. The jump is case-insensitive.
- F26 · #2212 (050bcceb) · `Source/Core/src/Config/JiraBackendInstancesPure.cpp:165` · **userVisible** — `ReplaceExtras` followed the active extra Jira site by list position, so removing a row in front of it switched the live site. It follows the row by identity (`originalDomain`).
- F42 · #2223 (6bef56dc) · `Source/Core/src/Sync/TicketSyncService.cpp:976` · **userVisible** — a failed ancestor fetch kept `FullSyncCompleted` true and purged cached ancestors. Marked incomplete (see F44); ancestors are de-duplicated across hops.
- F47 · #2226 (9eca306d) · `Source/Core/src/Tracker/JiraUserAndMeta.cpp:58` · **userVisible** — a failure mid-way through `FetchUsers` returned a partial roster, which then replaced the saved offline roster. `outUsers` is cleared on every failure and an empty result never overwrites the roster.
- F49 · #2228 (d22455bb) · `Source/Core/src/Tracker/JiraIssueSearch.cpp:361` · **userVisible** — Jira search stopped at its size/count/page caps silently. Each cap now appends a truncation warning (shared `SearchFetchGuards.h`).
- F50 · #2228 (d22455bb) · `Source/Core/src/Tracker/PlaneIssueSearch.cpp:404` · **userVisible** — Plane search, same silent truncation as F49; same fix.
- F55 · #2231 (1b85a392) · `Source/Core/include/ViewColumnsPure.h:128` · **userVisible** — `NormalizeViewDefinition` kept column keys the grid cannot render, so the rendered order never matched the view. Unrenderable keys are dropped; `view.*` reads a bare field id as `field:<id>`.
- F56 · #2231 (1b85a392) · `Source/Core/src/Ui/SmatchetUI.cpp:1445` · **userVisible** — the layout autosave was deferred indefinitely while the query strip was up and was lost at exit. It now saves the layout with the confirmed query, and `~SmatchetUI` flushes a pending save.
- F60 · #2233 (af3de917) · `Source/Core/src/AppController_PaneContexts.cpp:776` · **userVisible** — the change-probe merge replaced a row without carrying lazy comment fields forward, so comments vanished until the next enrichment. The carry-forward now runs before the compare.
- F64 · #2236 (f5e8a508) · `Source/Core/src/Ui/SmatchetPreferencesUi_Shell.cpp:233` · **userVisible** — the Save & Sync button had a hard-coded 140 px width and clipped its label at large fonts / HiDPI. The width is computed from the label.
- F103 · #2243 (5c23c3f4) · `Source/Core/src/Ui/SmatchetStatusBarUi.cpp:275` · **userVisible** — the auto-hide status bar was brought to the display front every frame, over open popups and menus. It is raised only when no popup is open.
- F96 · #2249 (e6a977b2) · `Source/Core/src/Persistence/IssueTransitionsCacheService.cpp:172` · **userVisible** — `RememberLearned` dropped the whole learned transition set when one target equalled the from-status. Only flagged self-targets (`isGlobal`/`isLooped`) are dropped.
- F108 · #2250 (c6d50588) · `Source/Core/src/Ui/SmatchetGridColumnInteraction.cpp:101` · **userVisible** — ImGui 1.92 single-column auto-fit was overwritten by the width sync the same frame. The column being auto-fitted is skipped (`PendingSingleColumnAutoFit`).
- F85 · #2257 (12228c29) · `Source/Core/src/Sync/PendingActionQueueService.cpp:362` · **userVisible** — a failed comment dedupe fetch flattened the error to Unknown, so a provably-unsent comment stayed `ambiguous`. The fetch keeps its kind (`StateAfterFailedDedupeCheck`).
- F74 · #2259 (c68640f1) · `Source/Core/src/TicketFieldEditor_Worklog.cpp:167` · **userVisible** — an ambiguous worklog add reported plain success. It is flagged `NeedsReview` and shows a review toast (en + fr).
- F75 · #2262 (bd49dfec) · `Source/Core/src/Sync/OfflineQueueService.cpp:1202` · **userVisible** — the estimate conflict check ignored the other estimate field and had no path without a base. Estimate payloads re-fetch and refresh the untouched estimate.
- F93 · #2265 (e756d1e9) · `Source/Core/src/Ui/SmatchetUI.cpp:342` · **userVisible** — see F47 (UI half: an empty user list is never stored or saved offline).
- F94 · #2265 (e756d1e9) · `Source/Core/src/EditMetaCacheService.cpp:396` · **userVisible** — the edit-metadata prune erased a live per-type entry, losing the type's saved permissions for the session. It demotes the entry instead.
- F98 · #2267 (d797b9d2) · `Source/Core/src/AppController_PaneContexts.cpp:394` · **userVisible** — a restored pane field catalog was never treated as populated (`fieldCatalogEverLoaded_` stayed false). `fieldCatalogRestored_` now counts.
- F89 · #2271 (80b85feb) · `Source/Core/src/AttachmentDiskCache.cpp:48` · **userVisible** — an attachment with a non-ASCII file name failed to open (ShellExecuteA, narrow ifstream). Opened via `ShellExecuteW` and read through ghc paths.
- F90 · #2271 (80b85feb) · `Source/Core/src/Tracker/TrackerGridFieldDisplay.cpp:359` · **userVisible** — the watchers/votes/watch-self futures were not drained at teardown and could outlive the AppController they reference. All three are drained.
- F79 · #2273 (0a6dfff0) · `Source/Core/src/Ui/SmatchetUI.cpp:713` · **userVisible** — a site switch cleared the catalog through `SetFieldCatalog`, which also persisted the empty catalog. New `ClearFieldCatalogInMemory` never writes the snapshot.
- F82 · #2276 (b2594e47) · `Source/Core/src/Ui/ImGuiHotkey.cpp:317` · **userVisible** — wheel bindings fired on the bare sign of every wheel event (touchpads zoomed many steps per gesture), and `AdjustFontSize` saved synchronously. Wheel deltas accumulate to whole notches; the save goes through the config-save worker.
- F105 · #2280 (385f3833) · `Source/Core/src/Tracker/TrackerHttpPure.cpp:147` · **userVisible** — the issue-exists probe treated only 404 as deleted; GitHub returns 410 Gone for a deleted issue. A GitHub 410 now reads as deleted only when the body says so (GitHub also answers 410 when Issues are disabled, which must not purge the repo's cached issues).

**LOW (10)**
- F8 · #2197 (f9bacb16) · `Source/Core/src/Config/ConfigManager_Load.cpp:924` · **userVisible** — the legacy-secret migration re-save wrote an image read before the RMW lock, so it could revert a queued UI snapshot. `SaveSecretMigration` takes the lock, lets a pending snapshot win and skips a file that changed since it was read.
- F11 · #2202 (b1d18043) · `Source/Core/src/Ui/SmatchetGridSearchUi.cpp:69` · **userVisible** — the grid filter used the raw box text while the classifier used the trimmed text, so stray spaces filtered everything out. The filter trims.
- F19 · #2207 (c5d56e5f) · `Source/Core/src/Ui/SmatchetPreferencesUi_Templates.cpp:49` · **userVisible** — the parent-hierarchy preference tooltip described a single-level top-up. Rewritten (also F91/F92 docs).
- F92 · #2207 (775cef12) · `Source/Core/src/Ui/SmatchetPreferencesUi_Templates.cpp:50` · **userVisible** — see F19.
- F27 · #2212 (050bcceb) · `Source/Core/src/Ui/SmatchetPreferencesUi.cpp:1142` · **userVisible** — a rejected extra Jira site (empty or duplicate host) was dropped silently. A toast says so (en + fr).
- F38 · #2219 (a0132eb5) · `Source/Core/src/Ui/SmatchetActiveProjectGridTable.cpp:684` · **userVisible** — the row hover highlight used the unclipped row rect and painted over the header / outside the body. Clamped to `BgClipRect`.
- F99 · #2230 (49b5cccc) · `Source/Core/include/SmatchetDragCheckbox.h:146` · **userVisible** — the drag-checkbox press frame could paint rows drawn after the origin row. Painting waits for the next frame (`!mousePressed`).
- F97 · #2249 (e6a977b2) · `Source/Core/src/TicketFieldEditor.cpp:791` · **userVisible** — the status combo read "live" from `freshness == Fresh`, mislabelling a just-learned set. `GetAvailableTransitions` reports `fromLive`.
- F86 · #2257 (12228c29) · `Source/Core/src/Sync/PendingActionQueueService.cpp:393` · **userVisible** — a provably-not-applied send was archived while its row still read `sending`. The claim is released before archiving.
- F109 · #2298 (3b9c2515) · `Source/Core/src/Ui/MarkdownToAdf.cpp:342` · **userVisible** — an image with neither src nor alt, or a mention with an empty id, emitted an empty ADF text node that Jira rejects. Both are skipped.

### Fixed — internal debt, 17 MEDIUM + 49 LOW, indexed by file

All `userVisible:false`, all fixed in the Batch 26 host PRs unless marked. Listed per file; the full text is in the JSONL.

- `.coderabbit.yaml` — 1 LOW — #2212:152 (F28)
- `.github/actions/cr-finding-gate/action.yml` — 2 MEDIUM — #2209:533 (F21), #2209:255 (F23)
- `.github/workflows/cr-finding-gate.yml` — 1 LOW — #2209:38 (F24)
- `Source/Core/include/Config/ConfigManager.h` — 1 LOW — #2197:873 (F9)
- `Source/Core/include/SmatchetDragCheckbox.h` — 1 LOW — #2230:40 (F100)
- `Source/Core/include/Ui/SmatchetGridUiSupport.h` — 1 LOW — #2202:31 (F12)
- `Source/Core/src/Commands/ViewCommands.cpp` — 1 LOW — #2231:361 (F57)
- `Source/Core/src/Persistence/AGENTS.md` — 1 LOW — #2257:12 (F87)
- `Source/Core/src/Sync/AGENTS.md` — 1 MEDIUM — #2207:15 (F91)
- `Source/Core/src/Sync/TicketSyncService.cpp` — 1 MEDIUM + 1 LOW — #2223:916 (F43), #2225:1032 (F45)
- `Source/Core/src/Tracker/PlaneIssueSearch.cpp` — 1 LOW — #2228:247 (F52)
- `Source/Core/src/Tracker/TrackerFieldCatalog.cpp` — 1 LOW — #2234:608 (F61)
- `Source/Core/src/Ui/SmatchetAiAssistantUi.cpp` — 1 LOW — #2202:1169 (F13)
- `Source/Core/src/Ui/SmatchetOfflineQueueUi_Actions.cpp` — 1 LOW — #2273:240 (F80)
- `Source/Core/src/Ui/SmatchetPreferencesUi.cpp` — 1 LOW — #2236:1414 (F65)
- `Source/Core/src/Ui/SmatchetUI.cpp` — 1 MEDIUM — #2235:395 (F62)
- `agents/scripts/core/classify-layer-consumers.sh` — 1 LOW — #2180:104 (F0; layer PR)
- `agents/scripts/core/lock-staleness-sweep.sh` — 1 LOW — #2195:254 (F4; layer PR)
- `agents/scripts/core/record-review-verdict.sh` — 1 MEDIUM — #2221:96 (F40; layer PR)
- `agents/scripts/core/safe-admin-merge.sh` — 1 LOW — #2209:288 (F25; host + layer PR)
- `agents/scripts/core/seed-agent-layer-repo.d/README.md` — 1 MEDIUM + 1 LOW — #2217:76 (F34; host + layer PR), #2217:107 (F35; layer PR)
- `agents/scripts/core/seed-agent-layer-repo.sh` — 3 MEDIUM — #2217:700 (F33; superseded by #2319), #2218:385 (F36; layer PR), #2287:88 (F84; superseded by #2321 (the layer ships its own .gitattributes))
- `agents/scripts/core/seed-audit-sweep.py` — 1 MEDIUM — #2218:152 (F37; layer PR)
- `docs/CONTEXT.md` — 1 LOW — #2247:31 (F70)
- `docs/audits/DEVIATION_AUDIT_2026-08-16.md` — 2 LOW — #2277:204 (F83), #2290:152 (F110)
- `docs/guides/cli.md` — 1 LOW — #2231:206 (F58)
- `docs/guides/parent-hierarchy.md` — 2 LOW — #2207:21 (F17), #2207:112 (F18)
- `docs/plans/drag-to-paint-checkbox-lists.md` — 1 LOW — #2230:5 (F101)
- `docs/plans/offline-first.md` — 1 LOW — #2238:139 (F67)
- `docs/self-improvement/categories/debt/2026-09-20-cell-editor-commit-closes-combo-mid-gesture.md` — 1 LOW — #2230:12 (F102)
- `docs/self-improvement/categories/debt/2026-09-30-internal-command-dispatch-from-args-json.md` — 1 LOW — #2272:7 (F77)
- `docs/self-improvement/categories/debt/2026-10-01-dock-window-layout-repair-helpers.md` — 1 LOW — #2275:12 (F81)
- `docs/self-improvement/categories/infra/2026-10-04-native-auto-merge-merges-past-a-red-non-required-check.md` — 1 MEDIUM — #2292:45 (F106)
- `docs/self-improvement/categories/process/2026-08-18-merge-snapshot-ledger-28-pr-hole.md` — 1 LOW — #2295:90 (F104)
- `docs/self-improvement/categories/process/2026-09-07-rerunning-a-body-reading-gate-replays-a-frozen-payload.md` — 1 LOW — #2204:72 (F95)
- `docs/self-improvement/categories/process/2026-09-10-orphaned-lock-release-has-no-direct-write-path.md` — 1 LOW — #2211:7 (F88; host + layer PR)
- `docs/self-improvement/categories/process/2026-09-12-plan-lock-out-of-band-waives-the-whole-gate-with-no-disposition-trail.md` — 2 LOW — #2214:55 (F29), #2214:56 (F30)
- `docs/self-improvement/categories/process/2026-09-14-review-gate-substantive-check-is-cpp-only-so-gate-scripts-self-edit-exempt.md` — 1 LOW — #2221:61 (F41)
- `docs/self-improvement/categories/tooling/2026-09-30-wrapped-deviation-markers-never-expire.md` — 1 LOW — #2272:7 (F76)
- `docs/self-improvement/categories/tooling/2026-10-04-postmortem-owed-graphql-504-reads-as-clean.md` — 1 LOW — #2292:39 (F107)
- `docs/self-improvement/postmortems.md` — 2 LOW — #2214:225 (F31), #2247:287 (F71)
- `docs/self-improvement/recurring-finding-classes.md` — 1 LOW — #2247:48 (F69)
- `scripts/dev/trigger-coderabbit-review.sh` — 1 MEDIUM — #2209:147 (F22)
- `scripts/publish/SIGNING.md` — 1 LOW — #2193:189 (F3)
- `scripts/publish/setup-trusted-signing-sp.sh` — 1 MEDIUM — #2206:133 (F16)
- `tests/Core/JiraUserAndMetaHttp.test.cpp` — 1 LOW — #2226:186 (F48)
- `tests/Core/JqlSearchGuards.test.cpp` — 1 LOW — #2228:12 (F51)
- `tests/Core/KeyedLookupCache.test.cpp` — 1 LOW — #2240:127 (F68)
- `tests/bats/lint_rules.bats` — 1 LOW — #2247:1112 (F72; layer PR)
- `tests/bats/release_signing_selectors.bats` — 1 MEDIUM — #2193:159 (F2)
- `tests/bats/safe_admin_merge.bats` — 1 LOW — #2299:456 (F111; layer PR)
- `tests/ui/grid_parent_hierarchy.test.cpp` — 2 LOW — #2208:204 (F20), #2225:246 (F46)
- `tests/ui/mobile_desktop_layout_roundtrip.test.cpp` — 1 LOW — #2235:135 (F63)
- `tests/ui/offline_first.test.cpp` — 1 MEDIUM — #2253:279 (F73)
- `tools/bug-report-relay/README.md` — 1 MEDIUM — #2196:134 (F6)
- `tools/bug-report-relay/package.json` — 1 LOW — #2196:10 (F7)

**Clean (34 units, surviving lines read in full, no findings):** #2164, #2184, #2185, #2187, #2189, #2190, #2192, #2194, #2200, #2201, #2202 (1 of its units), #2203, #2207 (5 of its units), #2210, #2213, #2220, #2222, #2224, #2232, #2242, #2245, #2248, #2255, #2263, #2285, #2286, #2288, #2289, #2293, #2294.

**Fully superseded (4 units, no review surface):** #2181, #2229, and two #2207 constituents (`382fd171a`, `98cb236b5`) — every introduced line was changed or removed by a later PR; excluded by construction.

## Batch 25 — #2160–#2161 + #2176–#2179 (6-PR sweep, 2026-09-06)

Coverage: **6 reviewed — 5 with findings, 1 clean, 0 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 0 HIGH, 3 MEDIUM, 5 LOW** (8 findings, 1 `userVisible`). **The frontier is now #1–#2179 contiguous for PRs merged as of 2026-09-06; the next sweep resumes from #2180 — plus #2151 and #2164, the two PRs still open below the frontier at sweep time (late-merge rule below).** Reviewer agents inherited the session model; 6/6 returned, ~0.48M tokens, ~4 min.

**Two computed ranges, not one.** #2160 and #2161 were open PRs when Batch 24 swept [2160, 2175] and merged into that frontier afterwards (#2161 ~1h40m after Batch 24 landed, #2160 on 2026-09-06) — Batch 24's "resume from #2176" pointer would have skipped both forever. The work-list therefore came from two `historical-review-worklist.sh --json --merged-list` runs against the GitHub merged list: `--range 2160 2161` → *{authoritative: 2, scraped: 2, missed: [], covered: 2, units: 2}* and `--range 2176 2179` → *{authoritative: 4, scraped: 4, missed: [], covered: 4, units: 4}*. #2162–#2175 were already covered by Batch 24; #2180–#2185 are open PRs at sweep time and belong to the next batch. No merge-commit PRs, so no constituent expansion.

> **Late-merge rule (new, closes this batch's own #2177 finding):** a frontier is only contiguous for PRs that were *merged* when the sweep ran; a PR numbered below the frontier but still open can merge later and would never be enumerated by a `frontier+1` work-list. So every batch must **name the PRs still open below its frontier**, and the next sweep must check each one against the GitHub merged list and add it (as its own `--range N N` unit) when it has merged. Open below the frontier at this sweep: **#2151** (bot/plan-locks-sync) and **#2164** (test-gate-selftests Windows false-red). #2180–#2185 are outside the range and belong to the next batch regardless.
>
> **Young-slice caveat (fourth consecutive batch):** #2176–#2179 merged 7 days before the sweep and #2178 the same day, so ~0 lines are superseded on those; only #2179 (85/222 alive) carries real "survived N later PRs" evidence.

The headline is a **user-visible round-trip break in the JQL display-name rewrite** (#2176): a single-word display name that is a JQL keyword (`Empty`, `And`, `In`, …) or is id-shaped is inserted bare and refused by the reverse walk, so the saved / sent query silently loses the account id — elevated per ADR-0014 to **Issue #2186**. The other seven findings are internal debt: the stale resume pointer this batch corrects (#2177), a plan + ADR citing a script path that never existed (#2160), two pre-broken roadmap links and a ledger line contradicting its own PR (#2161), and a dead grep alternation in a process ledger entry (#2179). #2178's 37-file DRY consolidation was verified helper-by-helper against the removed per-TU copies and is clean.

### Actionable set — CRITICAL / HIGH / every `userVisible` finding (1)

Full problem + fix. Everything below this block is one-line; the complete structured set, fixes included, is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl).

**MEDIUM (1)**
- **#2176 (17aa5c63) · `Source/Core/src/Tracker/JqlUserDisplayPure.cpp:330`** · **userVisible** — `RenderQueryWithUserNames` emits `InsertForValueToken(name)`, which leaves a display name BARE when it is made only of id-chars, but never checks that the bare token survives the inverse walk. `RenderQueryWithAccountIds` classifies a bare token as a keyword before it reaches `mapUserValue` (`IsClauseBreakKeyword` / `IsValuePositionKeyword` at lines 225/233 precede the `inUserValue` branch at 239), and the name→id lambda refuses anything `LooksLikeAccountId` (line 376). Verified with a harness against HEAD: a user named "Empty" turns `assignee = 5b10ac8d82e05b22cc7d4ef5` into `assignee = Empty`, and the reverse map returns it unchanged → the view of record / wire query silently becomes an unassigned filter; a user named "And" yields `assignee = And AND project = X` (JQL syntax error); a UUID-shaped display name is likewise never mapped back. The round-trip guard at line 327 checks only name uniqueness, violating the header contract (`JqlUserDisplayPure.h:36-42`) that the editor only shows a rewrite the reverse mapping can undo. **Fix:** in the id→name lambda refuse the rewrite when `!QueryValueNeedsQuotes(name)` and the lowered name is a clause-break / value-position keyword, or when `LooksLikeAccountId(name)`; or force-quote such names via `QueryQuotedValue` (a quoted token bypasses the keyword checks), keeping the id-shape refusal. Add tests for "Empty", "And" and a UUID-shaped name asserting `RenderQueryWithAccountIds(RenderQueryWithUserNames(q)) == q`. → **Issue #2186**.

### Internal debt — 2 MEDIUM + 5 LOW, indexed by file

All `userVisible:false`. Listed per file rather than per finding — the full problem + fix for every row below is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl), keyed by `pr` + `file` + `line`.

- `docs/self-improvement/historical-review-findings.md` — 1 MEDIUM — #2177:684 — **closed by this batch** (resume pointer corrected + late-merge rule above)
- `docs/plans/agent-surface-extraction-repo.md` — 1 MEDIUM — #2160:69
- `docs/adr/0025-agent-surface-extraction-submodule.md` — 1 LOW — #2160:13
- `docs/guides/testing-surface.md` — 2 LOW — #2161:151, #2161:192
- `docs/self-improvement/categories/infra.md` — 1 LOW — #2161:15
- `docs/self-improvement/categories/process/2026-08-30-cr-gate-auto-nudge-is-bot-authored-so-coderabbit-ignores-it.md` — 1 LOW — #2179:39

**Clean (1, surviving lines read in full, no findings):** #2178.

**Fully superseded (0, no review surface):**  — every introduced line was changed or removed by a later PR; excluded by construction.

## Batch 24 — #2160–#2175 (6-PR sweep, 2026-08-29)

Coverage: **6 reviewed — 4 with findings, 2 clean, 0 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 0 HIGH, 3 MEDIUM, 2 LOW** (5 findings, 0 `userVisible`). **The frontier is now #1–#2175 contiguous; the next sweep resumes from #2176.** Reviewer agents inherited the session model; 6/6 returned, ~0.42M tokens, ~3 min.

**First batch whose header triple is COMPUTED end-to-end.** The work-list came from `historical-review-worklist.sh --json --range 2160 2175 --merged-list` and the whole object was passed as the sweep workflow's `args`; the coverage line above is the workflow's own `result.coverage` — *{authoritative: 6, scraped: 6, missed: [], covered: 6, units: 6}* — closing the part-3 loop on its first real use. #2160/#2161/#2164/#2167–#2173 in the range are Issues or unmerged PRs, which is why 6 PRs cover [2160, 2175].

> **Young-slice caveat, extreme case:** every PR in this range merged within hours of the sweep, so ~0 lines were superseded and the pass is an ordinary re-review with no "survived N later PRs" evidence. Swept now by explicit maintainer request ("run another sweep batch when 2175 lands").

Three of the five findings are on this session's own docket PRs — the program reviewing its own output, as intended. The sharpest is on the part-3 change itself: the tracked sweep workflow collapses `--json` units to bare PR numbers, discarding the pre-resolved `sha` that the pr+sha unit shape exists to carry (merge-commit constituents and gh-less environments regress to the resolution path the gate was built to bypass). All five are internal debt (`userVisible:false`) — no ADR-0014 elevations this batch.

### Internal debt — 3 MEDIUM + 2 LOW, indexed by file

All `userVisible:false`. Listed per file rather than per finding — the full problem + fix for every row below is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl), keyed by `pr` + `file` + `line`.

- `agents/project/workflows/historical-review-sweep.js` — 1 MEDIUM — #2175:52
- `agents/scripts/core/archive-backlog-entry.sh` — 1 MEDIUM — #2165:426
- `agents/scripts/core/test-backlog-counts.sh` — 1 LOW — #2165:123
- `scripts/dev/verifier-produce.py` — 1 MEDIUM — #2163:205
- `scripts/publish/release-github.sh` — 1 LOW — #2174:226

**Clean (2, surviving lines read in full, no findings):** #2166, #2162.

**Fully superseded (0, no review surface):**  — every introduced line was changed or removed by a later PR; excluded by construction.

## Batch 23 — #2067–#2159 (76-PR sweep, 2026-08-29)

Coverage: **76 reviewed — 25 with findings, 49 clean, 2 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 0 HIGH, 16 MEDIUM, 24 LOW** (40 findings, 7 `userVisible`). **The frontier is now #1–#2159 contiguous; the next sweep resumes from #2160.** Reviewer agents inherited the session model this batch (the per-agent model pin was dropped rather than pinned to the opus/high grade Batches 1–22 used); 76/76 returned, ~2.0M tokens. The run was paused mid-sweep on a usage limit and resumed from the workflow cache — completed units replayed, the remainder ran live; no unit was double-reviewed or lost.

Work-list computed, not asserted, via [`historical-review-worklist.sh`](../../agent-layer/agents/scripts/core/historical-review-worklist.sh) `--range 2042 2159` (with `--merged-list`, since this container has no `gh`): *authoritative merged PRs 76 / develop-log scrape 76 / scrape MISSED none / coverage 76/76 → 76 review units*. #2042–#2066 are Issues (the Batch 20-REDO/21 ADR-0014 elevations), not PRs, which is why the first reviewed PR is #2067; no merge-commit PRs in the range, so no constituent expansion.

> **Young-slice caveat, third consecutive batch:** the range spans merges 0–13 days old, so only 2 of 76 PRs were fully superseded and most digests show every introduced line still alive. The findings are real, but the "survived N later PRs" evidence an aged slice carries is thin here — same effect Batches 21 and 22 recorded.

**Zero CRITICAL/HIGH for the first time in the program.** The actionable set is 7 `userVisible` findings (5 MEDIUM, 2 LOW) — all product-code candidates for ADR-0014 elevation to GitHub Issues; the remaining 33 are internal debt (gate scripts, ledger prose, doc drift).

### Actionable set — CRITICAL / HIGH / every `userVisible` finding (7)

Full problem + fix. Everything below this block is one-line; the complete structured set, fixes included, is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl).


**MEDIUM (5)**
- **#2084 (b703b68e) · `Source/Core/src/Ui/SmatchetAiAssistantUi.cpp:1520`** · **userVisible** — In ApplyAssistantDocking's steady-state branch, d.assistantSideFallback is recomputed as if SetNextWindowDockID(targetDockId, ImGuiCond_FirstUseEver) landed, but that write is a no-op for a window restored from imgui.ini (ImGui strips FirstUseEver from SetWindowDockAllowFlags for ini-created windows, and after the first applied dock write). When the preferred side's dock node becomes live while the panel sits ini-docked on the other side (the exact #2048 recovery path: pref=secondary, prior-session fallback saved the panel to primary, then a layout reset / newer default ini re-cuts the secondary bar), the fallback resets to -1 while the panel never moves — AiAssistantEffectiveOnSecondary then reports the wrong side, the swap button label/tooltip describe where the panel is not, and the first swap click is a dead no-op (it re-docks the panel to where it already is). This violates the survivor comment's own contract that the override is recorded 'only on a frame that really issues a dock write'. **Fix:** In the FirstUseEver branch, derive assistantSideFallback from where the panel is ACTUALLY docked (e.g. after Begin, compare the live window's DockNode id against kSecondarySideBar) instead of from targetDockId; or only write the fallback when the dock write can actually apply (window not yet created / SetWindowDockAllowFlags still allows FirstUseEver), leaving the previous fallback in place otherwise.
- **#2085 (1b7c9255) · `Source/Core/src/TicketFieldEditor.cpp:1136`** · **userVisible** — Single-slot in-flight latch: `s_WorklogSubmitInFlightIssueId = issueId;` unconditionally overwrites an outstanding different-ticket latch. Save on A -> Cancel -> open B -> Save (latch := B) -> re-open A: WorklogSubmitOutstandingFor(B, A) is false, SubmitInFlight seeds false, Save re-enables while A's POST is still running -> a second worklog for one intent, the exact duplicate class this PR fixed, reopened via a two-ticket interleaving. **Fix:** Track outstanding submits in a container (e.g. std::set<std::string> of in-flight issue ids) instead of one string; post-back erases its own id. Seeding and the HandleWorklogSave gate query the set.
- **#2085 (1b7c9255) · `Source/Core/src/TicketFieldEditor.cpp:1157`** · **userVisible** — Re-open the SAME ticket mid-POST: open seeds SubmitInFlight=true (line 1048) and burns a fresh Gen (line 1054), so when the post-back lands, the latch is cleared (1148) but CallbackIsStale fires on the Gen mismatch and returns after the toast — the SubmitInFlight=false release at line 1170 never runs for the re-opened instance. Save stays disabled with a perpetual 'Saving worklog...' cue until the dialog is closed and re-opened; after a failed POST this blocks the user's retry. **Fix:** In the stale branch, when s_ActiveWorklogState.Initialized && s_ActiveWorklogState.IssueId == issueId, also set s_ActiveWorklogState.SubmitInFlight = false before returning (the POST the seed represented has completed).
- **#2149 (aab05760) · `Source/Core/src/Tracker/JiraUserAndMeta.cpp:534`** · **userVisible** — FetchUsersByAccountIds pagination advances startAt by the requested page size (page * kMaxIdsPerCall = 128) instead of the count of results the server actually returned. The comment (lines 517-519) claims a server that clamps the page size below maxResults still yields every user, but if Jira clamps user/bulk to e.g. 50, page 0 returns users 0-49 with isLast:false, the next request jumps to startAt=128, and users 50-127 are silently never fetched — their account ids stay unnamed hashes in the readable echo. The multi-page test (tests/Core/JiraUserAndMetaHttp.test.cpp:350) masks this: its handler returns the second page for any non-zero startAt, never asserting the follow-up startAt is correct. **Fix:** Advance startAt by the number of values actually returned per page (accumulate a per-chunk fetched count from FetchJiraUserArray — e.g. return the page's array size via an out-param, or read the page bean's maxResults) instead of page * kMaxIdsPerCall; tighten the multi-page test so the second scripted page only matches the startAt a correctly-advancing client would send (the clamped-page-size value, e.g. 1 in the existing fixture).
- **#2154 (10b0711c) · `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp:224`** · **userVisible** — The "##PaneNewOnBackend" popup lists every credentialed backend including the pane's OWN backend, and its view submenu arms paneAddRequest with targetBackendKey == src->backendKey plus a specific targetViewId. ApplyPaneAddAndCloseRequestsCore (SmatchetGridPaneWindows_detail.cpp, crossBackend = !targetBackendKey.empty() && targetBackendKey != src->backendKey) only honors targetViewId on the crossBackend branch; the same-backend branch copies src->viewId and inherits the snapshot, so picking a specific saved view of the current backend silently opens a duplicate of the CURRENT view — the user's view selection is dropped. **Fix:** Either skip the pane's current backend in the picker loop (the caret tooltip already says "different tracker backend"), or honor targetViewId in the same-backend apply branch (set dup.viewId = ResolveNewPaneView(...) and skip the snapshot inherit when targetViewId differs from src->viewId).

**LOW (2)**
- **#2085 (1b7c9255) · `Source/Core/src/TicketFieldEditor.cpp:1161`** · **userVisible** — Localization keys worklog.toast.saved_title, worklog.toast.failed_title (lines 1161/1165) and worklog.cancel_inflight_tooltip (line 1369) are used via SmatchetLocalization::T with English fallbacks but were never added to the SmatchetLocalization.cpp table (only worklog.saving was) — these strings always render in English in the French locale, unlike every sibling worklog.* string. **Fix:** Add the three key rows with French translations to the worklog block in Source/Core/src/SmatchetLocalization.cpp.
- **#2088 (c12f395c) · `Source/Core/src/Tracker/TrackerGridFieldDisplayPure.cpp:416`** · **userVisible** — Worklog-cell tooltips are baked as English literals in the pure model (lines 416/423 and the composed '\n\nClick to log work / edit estimates.' at 431) and rendered via SmatchetLocalizedImGui::SetTooltip("%s", model.tooltip) — the wrapper translates only the format string ("%s" is a lookup miss), so fr-FR users see English tooltips on the worklog cell while the adjacent timespent cell shows the same text in French (it passes the literals as translation sources via TextUnformatted/Text, hitting the existing worklog.none / worklog.total table entries). Contradicts the PR's own 'two entry points cannot drift apart' intent; the French rows are unreachable from the worklog cell. **Fix:** Localize at the render sink instead of the model: in RenderWorklogField, for the no-work case emit the literal as a translation source (e.g. BeginTooltip + ImGui::TextUnformatted("No work logged yet. Click to log work.") like RenderTimeSpentButton), or add a flag to WorklogCellModel so the renderer picks the localized literal; append the 'Click to log work / edit estimates.' hint through a translating sink as well.

### Internal debt — 11 MEDIUM + 22 LOW, indexed by file

All `userVisible:false`. Listed per file rather than per finding — the full problem + fix for every row below is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl), keyed by `pr` + `file` + `line`.

- `agents/scripts/core/cr-oob-review-backfill.sh` — 2 MEDIUM, 1 LOW — #2119:316, #2126:336, #2119:338
- `agents/scripts/core/historical-review-worklist.sh` — 3 MEDIUM — #2068:70, #2068:141, #2068:164
- `scripts/dev/check-golden-provenance.sh` — 1 MEDIUM, 2 LOW — #2105:131, #2100:145, #2100:189
- `backlog/DEEP_REVIEW_2026-07-07.md` — 2 LOW — #2069:35, #2069:421
- `.github/workflows/build-and-test.yml` — 1 LOW — #2100:1383
- `Source/Core/include/Lua/LuaHookGuard.h` — 1 LOW — #2121:15
- `Source/Core/include/Ui/FieldPreviewLinePure.h` — 1 LOW — #2097:48
- `Source/Core/src/FileIo.cpp` — 1 LOW — #2122:70
- `Source/Core/src/Sync/TicketSyncService.cpp` — 1 LOW — #2147:497
- `Source/Core/src/Ui/SmatchetActiveProjectGridCells.cpp` — 1 LOW — #2123:145
- `Source/Standalone/StandaloneBoot_detail.cpp` — 1 LOW — #2096:152
- `agents/scripts/core/setup-branch-protection.sh` — 1 LOW — #2070:32
- `agents/scripts/core/test-agent-contract.sh` — 1 MEDIUM — #2150:106
- `agents/scripts/core/test-workflow-yaml.sh` — 1 LOW — #2080:67
- `agents/scripts/core/unwatched-pr-nudge.sh` — 1 MEDIUM — #2067:82
- `agents/scripts/project/lint-rules.d/00-common.sh` — 1 MEDIUM — #2090:125
- `docs/agent-rules/merge-gates.md` — 1 LOW — #2120:263
- `docs/plans/shipped/branch-protection-config-completeness.md` — 1 LOW — #2070:102
- `docs/plans/shipped/git-ref-plan-locks.md` — 1 MEDIUM — #2102:13
- `docs/self-improvement/categories/tooling/2026-08-16-cr-findings-pending-statuscontext-wedges-merge-gates.md` — 1 LOW — #2094:5
- `docs/self-improvement/cr-oob-review-backfill.md` — 1 LOW — #2119:36
- `tests/Lua/LuaTimeout.test.cpp` — 1 LOW — #2121:11
- `tests/bats/bucket_lane_launch_smoke.bats` — 1 MEDIUM — #2096:321
- `tests/bats/golden_provenance.bats` — 1 LOW — #2100:128
- `tests/bats/setup_branch_protection.bats` — 1 LOW — #2070:11
- `tests/support/LuaHostFixture.h` — 1 LOW — #2121:90

**Clean (49, surviving lines read in full, no findings):** #2159, #2158, #2157, #2156, #2155, #2153, #2152, #2148, #2142, #2141, #2140, #2138, #2137, #2136, #2135, #2134, #2132, #2131, #2130, #2129, #2128, #2127, #2125, #2124, #2118, #2117, #2116, #2115, #2114, #2113, #2112, #2111, #2108, #2107, #2106, #2103, #2098, #2095, #2089, #2087, #2086, #2081, #2077, #2076, #2075, #2074, #2073, #2072, #2071.

**Fully superseded (2, no review surface):** #2104, #2091 — every introduced line was changed or removed by a later PR; excluded by construction.

## Batch 22 — #2041–#2033 (7-PR sweep, 2026-08-16)

Coverage: **7 reviewed — 5 with findings, 2 clean, 0 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 1 HIGH, 7 MEDIUM, 5 LOW** (13 findings, 2 `userVisible`). **The frontier is now #1–#2041 contiguous; the next sweep resumes from #2042.** Reviewer model `code-review` (opus/high), 7/7 returned; ~0.49M tokens, ~9 min.

**First batch whose work-list was COMPUTED, not asserted.** Built with the new [`historical-review-worklist.sh`](../../agent-layer/agents/scripts/core/historical-review-worklist.sh) gate (shipped in this same PR, closing parts 1–2 of the merge-commit work-list entry): `--range 2033 2041` reported *authoritative merged PRs 7 / develop-log scrape 7 / scrape MISSED none / coverage 7/7 → 7 review units*. The coverage line above is that computed triple, not a hand count. No merge-commit PRs in this range, so no constituent expansion was needed — but the enumerators were cross-validated rather than assumed, which is the whole point.

> **Read the near-zero supersede rate as an artefact of timing, not as a clean range.** 0 of 7 PRs were fully superseded and 4 of the 7 show *every* introduced line still alive (`~235/235`, `~645/645`, `~717/717`). This slice was **hours old** when swept — running it this soon was an explicit maintainer decision — so the blame-survivor filter had nothing to subtract and the pass degraded into an ordinary re-review. That is the same effect Batch 21 recorded over an 8-day slice, more extreme here. The 13 findings are real; what this batch does **not** carry is the "survived N later PRs" evidence an older slice gives. **Age, not count** — recorded again because two consecutive batches have now paid this cost.

**Self-review note.** #2039 is this ledger's own previous PR, in scope like any other develop commit. Its review flagged that the 25 `userVisible` findings from Batches 20-REDO/21 were recorded as prose only rather than filed under ADR-0014 — correct at the moment it was reviewed, **already resolved**: they are now Issues **#2042–#2066**. Left in the record rather than deleted, since a finding that was true when made and has since been fixed is exactly what the ledger is for.

### Actionable set — CRITICAL / HIGH / every `userVisible` finding (2)

Full problem + fix. Everything below this block is one-line; the complete structured set, fixes included, is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl).


**HIGH (1)**
- **#2035 (52640de2) · `Source/Core/src/Commands/Builtin/BuiltinCommands_Debug.cpp:280`** · **userVisible** — debug.dump_self runs MiniDumpWriteDump inline on whatever thread dispatched it. That is correct for CLI/MCP, but the command palette dispatches synchronously on the UI thread (CommandPaletteUi::drainPendingDispatch called from the palette draw at CommandPaletteUi.cpp:254), so a palette invocation suspends every thread and blocks the render loop for the whole dump write (hundreds of ms to seconds) with no progress cue. The plan itself notes the Pillar-2 scanner fires here. **Fix:** Keep the inline path only for non-UI sources: when ctx.Source is the palette/UI, run the write on a worker thread and return an async/pending result, or at minimum show a modal busy cue, so the render loop is never blocked by MiniDumpWriteDump.

**LOW (1)**
- **#2034 (?) · `Source/Core/src/Ui/SmatchetActiveProjectGridUi.cpp:213`** · **userVisible** — Every extra pane passes the same unregistered layout key "grid-pane" to repairTopLevelWindow. The unregistered key correctly skips the re-dock arm, but still reaches DefaultLayoutRectFor("grid-pane", 420, 300), which falls through to the centered-default rect. With d.layoutForceDefaultsFrames > 0 (Reset Layout), or when several floating extra panes are off-screen/degenerate, every floating extra pane is snapped to the identical centered rect and they stack exactly on top of one another — the same one-key-for-N-windows class this PR fixed for docking, left in place for rect repair. **Fix:** Derive the fallback rect per pane (cascade-offset by pane index, or keep the pane's own position and only clamp size/on-screen) instead of one shared centered rect for all "grid-pane" windows.

### Internal debt — 7 MEDIUM + 4 LOW, indexed by file

All `userVisible:false`. Listed per file rather than per finding — the full problem + fix for every row below is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl), keyed by `pr` + `file` + `line`.

- `docs/audits/AGENTIC_INFRA_AUDIT.md` — 1 MEDIUM, 1 LOW — #2033:7, #2033:173
- `docs/self-improvement/historical-review-findings.md` — 1 MEDIUM, 1 LOW — #2039:24, #2039:59
- `Source/Core/src/Commands/Builtin/BuiltinCommands_Debug.cpp` — 1 MEDIUM — #2035:263
- `Source/Standalone/SmatchetCrashHandler.cpp` — 1 LOW — #2035:240
- `agents/scripts/core/merge-gates.sh` — 1 MEDIUM — #2033:754
- `agents/scripts/core/merge-watcher.py` — 1 MEDIUM — #2041:3196
- `docs/harness/claude-code/hooks/autoregister-pr.sh` — 1 MEDIUM — #2041:57
- `docs/plans/active/pane-add-dock-tab.md` — 1 MEDIUM — #2034:3
- `tests/Commands/BuiltinCommandsDispatch.test.cpp` — 1 LOW — #2035:353

**Clean (2, surviving lines read in full, no findings):** #2040, #2037.

**Fully superseded (0, no review surface):**  — every introduced line was changed or removed by a later PR; excluded by construction.

## Batch 21 — #2032–#1941 (86-PR sweep, 2026-08-16)

Coverage: **86 reviewed — 65 with findings, 14 clean, 7 fully superseded, 0 errored, 0 died.** Net: **1 CRITICAL, 6 HIGH, 67 MEDIUM, 105 LOW** (179 findings, 12 `userVisible`). **The frontier is now #1-#2032 contiguous; the next sweep resumes from #2033.** Survivor-filtered against `origin/develop` @ `3dc6695f` with `--against origin/develop` explicit. Reviewer model `code-review` (opus/high), 86/86 returned; ~5.21M tokens, ~84 min.

Work-list cross-validated against GitHub's merged list before running: 86 merged PRs in (#1940, #2032], and the squash-subject scrape agreed on all 86 (no merge commits in this range), so no constituent expansion was needed here.

**Supersede rate is near zero** — 7 of 86 fully superseded, and most survivors are days old. This range is 8 days of merges, so the blame-survivor filter had almost nothing to subtract and the pass degrades toward an ordinary re-review. That is the same effect the 2026-08-08 targeted pass recorded, and it is the standing argument for choosing the next slice by **age, not count**. Read the 179 findings with that in mind: they are real, but they are not the "survived N later PRs" signal an older slice gives.

#1941, #1952, #1954 and #1962 were re-swept deliberately even though the 2026-08-08 targeted pass covered part of them — that pass read only ~3,000 of their `Source/` survivor lines and its two fixes shipped in #1989, so those specific lines are re-attributed and drop out by construction, while the rest of each PR had never been swept. Excluding them would have reproduced exactly the coverage hole Batch 20 left.

**12 `userVisible` findings are Issue candidates under ADR-0014 and are NOT yet filed.**

### Actionable set — CRITICAL / HIGH / every `userVisible` finding (18)

Full problem + fix. Everything below this block is one-line; the complete structured set, fixes included, is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl).


**CRITICAL (1)**
- **#1941 (c7fb2236) · `Source/Core/src/Ui/SmatchetPreferencesUi_General.cpp:247`** · **userVisible** — DrawGeneralStorageSection re-resolves the storage preference every frame: ConfigManager::GetStoragePreference(runtimeAssetDir, kDefaultPref) does a FileExists() stat plus an ifstream open + line-by-line parse of smatchet_storage_mode.txt (ConfigManager_PathUtils.cpp:623-657), and GetUserDataDirectory()/GetStoragePreferenceFlagPath() run again at :300-301. This is synchronous disk I/O on the ImGui render path for every frame the General > Storage section is expanded — AGENTS.md Quality Pillar 2 states 'sync I/O on UI thread = code-review CRITICAL'. The section's own help text advertises the runtime-asset dir may be a network share or source-controlled tree, exactly where the per-frame stat+read stalls the UI thread. **Fix:** Resolve currentPref (and the two displayed paths) once on the section/page open-edge and cache it in UiDrawSession — the same pattern drawPreferencesTrackerTab already uses via RefreshCachedProjectsSnapshotOnOpen — and refresh the cached value only after a successful ConfigManager::SetStoragePreference.

**HIGH (6)**
- **#1952 (2df7bb4e) · `docs/harness/claude-code/hooks/lint-syntax-both.py:199`** — The new bare-filename banner filter plus the widened system-header allow-list turn the dual-target syntax gate into a fail-open: when a compile aborts at the first system header (the documented no-VS-Developer-shell case), every produced line is FP-filtered or is the banner, `real_lines` is empty, no failure is appended, and the hook exits 0 — reporting PASS for a run that never parsed a single first-party token. The PR's own self-improvement entry records that an injected `undeclared_symbol_probe()` returns rc=0. **Fix:** Distinguish "no first-party diagnostics" from "compilation never reached first-party code": if a TU's returncode!=0 and 100% of its lines matched FP patterns/banner, record an inconclusive result and emit a distinct non-zero-or-WARN outcome naming the missing `ninja-iter-clang` preset, instead of silently dropping the target.
- **#1957 (1ec9fb0c) · `scripts/publish/test-installer-smoke.sh:168`** — Bare `"$INSTALLER" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART` (and the identical uninstall call at line 115) invoke a native Windows exe with `/switch` args from Git Bash without `MSYS_NO_PATHCONV=1`. MSYS rewrites `/VERYSILENT` into `C:/Program Files/Git/VERYSILENT`, so Inno drops the silent switches and shows the interactive wizard — the smoke test hangs (or dies with "Installer exited non-zero") on any headless/CI run. This is the exact bug class the same PR introduced `native_exec()` for in release-github.sh, and the later `tests/bats/msys_argv_switches.bats` gate only inspects `$ISCC_EXE`/`$SIGN_TOOL`/`cmd.exe` sites, so these two survive unguarded. Note line 199 already uses `taskkill //F //PID`, showing the escaping was known. **Fix:** Prefix both invocations with `MSYS_NO_PATHCONV=1` (or a local `native_exec` helper), and extend msys_argv_switches.bats to cover `$INSTALLER`/`$uninstaller`/`signtool` call sites in tracked *.sh.
- **#1958 (cf622ad6) · `scripts/dev/worktree.sh:218`** — cmd_resync rewrites EVERY registry entry in the tree to the current branch/sha, with no self-filter. Running `worktree.sh resync` in the shared integration tree silently re-baselines other LIVE sessions' entries, so guard-head-drift.sh stops denying for them — the drift that already happened under those siblings is erased. git-janitor.sh solves the same problem by self-excluding via CLAUDE_SESSION_ID (documented in docs/agent-rules/process-rules.md line 87); resync has no equivalent. **Fix:** Re-baseline only the caller's own entry by default (match CLAUDE_SESSION_ID / SMATCHET_JANITOR_SELF_SESSION against the entry basename), and require an explicit flag (e.g. --all) to touch sibling entries.
- **#1996 (79891e09) · `agents/scripts/core/lib/script-freshness.sh:98`** — script_freshness_fingerprint_one sets SCRIPT_FRESHNESS_INCOMPLETE when EITHER side is missing, so a glob-matched file that exists LOCALLY but not on origin/develop (i.e. a newly added file on the working branch) blanks BOTH fingerprints and forces `unverifiable` — which warn_if_script_stale prints NOTHING for. Reproduced: in a repo declaring `entry.sh` + `rules.d/*.sh`, adding an untracked `rules.d/99-local-only.sh` AND drifting `entry.sh` away from origin/develop yields verdict=unverifiable and zero output, instead of the `stale` WARN. pre-ship.sh declares `agents/scripts/project/lint-rules.d/*.sh`, so any branch that adds one lint rule silently disables the whole freshness caveat — the false-green class this detector exists to prevent, one direction over from the develop-only case the same commit deliberately fixed to report `stale`. **Fix:** Treat a local-only glob match as 'ahead', not 'unknown': in the glob branch, when the develop blob is missing for a locally-matched file, drop that file from BOTH fingerprints (set _matched=true, do not set SCRIPT_FRESHNESS_INCOMPLETE) so the remaining declared files still decide fresh/stale. Keep the INCOMPLETE blanking only for the literal-relpath branch and for a locally-MISSING declared file. Add a bats case mirroring `glob: a file develop has and the checkout LACKS reads stale` for the reverse direction.
- **#2017 (c85b3521) · `agents/scripts/core/merge-gates.d/10-gate-filter.sh:140`** — $pureDocs reuses the is-pure-docs-diff.sh allow-list, which includes `agents/scripts/` — shell/gate code, not docs. It is then used as the ONLY guard on the comment-surface terminal-pass arm of $crreviewskipped (line 181), whose stated purpose is to stop a STALE CodeRabbit skip comment (comments persist across pushes) from fast-passing a fresh CODE push. A PR touching only `agents/scripts/**` (including merge-gates.sh / merge-gates.d/*.sh themselves) is classified pureDocs, so a leftover `## Review skipped` comment terminal-PASSes the CR bucket for an unreviewed gate-script push. Fail-open on the highest-leverage code class in the repo. **Fix:** Do not reuse the build-need allow-list as a review-safety allow-list. Bind a separate predicate for this arm, e.g. `all(test("^(docs/|backlog/|.*[.]md$)"))` (drop `agents/scripts/`), or additionally require the skip comment to be newer than the head commit's pushedDate.
- **#2020 (acccaddb) · `agents/core/code-review.md:37`** — The no-arg review scope is documented backwards. `git diff origin/develop...` is IDENTICAL to `git diff origin/develop...HEAD` (git substitutes HEAD for the omitted right side), so it is merge-base -> HEAD, committed-only. Verified in-repo: with README.md dirty, both forms omit it; only `git diff $(git merge-base origin/develop HEAD)` shows it. The doc asserts the opposite ("merge-base -> working tree, so unstaged hunks are in scope") and calls the HEAD form the one that "silently drops them". A reviewer following this contract reviews a diff that drops every unstaged hunk while being told it cannot — the exact fail-open the sibling `MM` rule at lines 43-48 was added to close. It also breaks the `--intent-to-add` claim on lines 39-40: intent-to-add files appear in worktree diffs, not in a commit-to-commit `A...B` diff. **Fix:** Replace the scope command with the two-dot/working-tree form: `git diff "$(git merge-base origin/develop HEAD)"` (merge-base -> working tree). Drop the false contrast against `origin/develop...HEAD` or restate it as `A...B` == committed-only in both spellings.

**MEDIUM (10)**
- **#1952 (2df7bb4e) · `Source/Core/src/Commands/Scenarios/UserInfoScreenshotScenarios.cpp:168`** · **userVisible** — Deferring `restoreState()` via QueuePostCaptureRestore makes the unwind conditional on another frame being drawn, but restoreState restores PERSISTED config fields (cfg.GitHubPat, GitCommitRepos, GitHubOwner, GitHubRepo, UiMode, VcsFeedLayout, WhisperSetupCompleted), not just session state. ScenarioCaptureQuiesce.h:57-61 asserts the opposite ("every field they restore is session-scoped, which is harmless") and explicitly blesses a process exiting before the drain. An in-process `scenario.run` whose app exits (or saves config) before the next frame persists the cleared GitHub PAT/repos and WhisperSetupCompleted=true to the user's config. **Fix:** Either keep the cfg-field unwind inline in OnFinish (only the g_ui view/identity pins need deferring), or drain the pending queue on shutdown as well; and correct the ScenarioCaptureQuiesce.h contract comment, which currently claims the deferred callbacks touch only session-scoped state.
- **#1962 (a7fa2a32) · `Source/Core/src/Ui/SmatchetUI.cpp:1111`** · **userVisible** — selectDockedTab() is called BEFORE the window's Begin(), and the focus request is consumed on that same frame (g_ui.requestUserInfoFocus cleared at :1117; the Preferences twin at SmatchetPreferencesUi.cpp:194 clears d.requestPreferencesFocus at :202/:211). ImGui only creates the ImGuiWindow inside Begin(), so on the first-ever open of the window in a process FindWindowByName() returns nullptr, selectDockedTab early-returns as a no-op, and the request is gone by the next frame — the exact 'comes up behind its sibling and stays there' failure the PR fixes can still occur on the first open when the sibling tab (Preferences / User Info) was created first. **Fix:** Keep the focus request armed until selectDockedTab actually resolves a window: either clear requestUserInfoFocus/requestPreferencesFocus only when FindWindowByName() succeeded (have selectDockedTab return bool), or re-arm for one extra frame when the window did not yet exist.
- **#1966 (1f42859f) · `Source/Core/src/Ui/SmatchetWindowExpand.cpp:258`** · **userVisible** — The per-frame pin (SetNextWindowDockID(0)/SetNextWindowPos/Size on WorkPos/WorkSize) IS the window's live state, and ImGui's settings writer snapshots Pos/Size/DockId off the live window (omitting DockId= while 0). Quitting the app while a window is expanded therefore persists it to imgui.ini as floating + fullscreen; on relaunch SmatchetUI_Layout's pendingReDockWindows force-redocks it to its DEFAULT slot, silently discarding the user's customised dock placement for that window. No test bucket can observe it (documented in docs/self-improvement/categories/test/2026-08-05-no-bucket-e-shutdown-relaunch-primitive.md). **Fix:** Make the transition ini-safe: either write the pre-expand WindowExpandSaved placement into the window's ImGuiWindowSettings entry when the override is applied, or drop the expansion (replay the saved placement) during shutdown before ImGui::DestroyContext saves, so the persisted state is the home slot.
- **#1984 (e8713063) · `Source/Core/src/Ui/SmatchetAiAssistantUi.cpp:1496`** · **userVisible** — ApplyAssistantDocking rewrites and persists the user's AssistantPanelOnSecondarySide preference whenever the requested side bar is not live. The block runs every frame and is not gated on assistantPendingSideSwap/needsReDock, so it fires even when no dock write happens (mouse held, or FirstUseEver already satisfied). Since kSecondarySideBar is cut by no DockBuilder call and is absent from the embedded default ini (per the PR's own debt note), an existing config with AssistantPanelOnSecondarySide=true is silently flipped to false on the first frame and ScheduleConfigSaveDetached persists it. The setting is lost durably, and the swap button is BeginDisabled in exactly that state, so the user cannot set it back. **Fix:** Record the fallback side only when a dock write actually lands (inside the targetDockId != 0 branch that consumes the pending flags) and keep it as a session-only override on UiDrawSession instead of persisting, so the stored preference returns once a real secondary node exists. Alternatively cut a real kSecondarySideBar node in the default layout, or delete the constant and the swap feature.
- **#1993 (bcd1e90d) · `Source/Core/src/Ui/SmatchetPreferencesUi.cpp:1196`** · **userVisible** — The keybinding-row match scan was reduced from every-frame to an edge-triggered cache whose invalidation set is incomplete. `prefsKeybindRowsMatchDirty` is set only in the Preferences keybindings editor (SmatchetPreferencesUi_Keybindings.cpp:430), but `d.cfg.Keybindings` is also mutated outside that editor — `quickBind_.Draw(d.cfg)` in SmatchetUI.cpp:1054 (toolbar / command-palette quick-bind) calls only `MarkKeybindingsDirty()`. With Preferences open under an active query, a quick-bind that adds/changes a matching hotkey leaves `prefsKeybindRowsMatchQuery` stale until the user edits the query or the language changes: the Shortcuts section stays hidden (or stays visible with zero matching rows) and the "showing N of M" readout disagrees with the rows. **Fix:** Invalidate at the single source of binding mutation rather than at each UI call site: have `MarkKeybindingsDirty()` (or the quick-bind path in SmatchetUI.cpp:1054) also set `d.prefsKeybindRowsMatchDirty = true`, or key the cache off a monotonically-bumped keybindings revision counter compared each frame in drawPreferencesWindow.
- **#1994 (d665b65e) · `Source/Core/include/Tracker/NewIssueInheritFields.h:25`** · **userVisible** — NewIssueInheritFieldIdsFor() has no kBackendGitHub branch, so a GitHub config falls through to cfg.NewIssueInheritFieldIds (the Jira list). TrackerConfig::NewIssueInheritFieldIdsGitHub is loaded (ConfigManager_Load.cpp:498), saved (ConfigManager_Save.cpp:100) and edited in Preferences (SmatchetPreferencesUi.cpp:243/981), but no draft path reads it — the user's "New issue: inherit fields from last row (GitHub)" setting is accepted, persisted and silently ignored. The PR documents this as a deliberately preserved known gap and pins it in tests, but it remains a live user-visible defect. **Fix:** Add `if (kind == kBackendGitHub) { return cfg.NewIssueInheritFieldIdsGitHub; }` and flip the pinning expectation in tests/Core/NewIssueInheritFields.test.cpp:72-83; or, if the behaviour change needs its own decision, disable/label the GitHub inherit-fields row in Preferences so the UI stops offering a setting nothing consumes.
- **#2013 (8579fd47) · `Source/Core/src/Ui/SmatchetToolbarUi.cpp:279`** · **userVisible** — The toolbar tooltip switched from BoundHotkeyDisplay(bindings, commandId) to BoundHotkeyDisplayAll(bindings, commandId, "{}"). The old call used the command-id-only rule (prefer the "{}" row, otherwise fall back to ANY row for that command); the new call uses semantic args matching against a hardcoded "{}" with no fallback. ToolbarButton carries its own ArgsJson (ToolbarConfig.h:31) and it is ignored here, so a customized toolbar button whose command is bound with non-default args (e.g. view.toggle.performance {"action":"show"}, view.sidebar.primary {"action":"toggle"}) now shows no shortcut at all where it previously showed one. **Fix:** Pass the button's own args: BoundHotkeyDisplayAll(cfg.Keybindings.Bindings, b.CommandId, b.ArgsJson) — matching what DispatchButton actually dispatches.
- **#2024 (964a05d8) · `Source/Core/src/AppController_PaneContexts.cpp:848`** · **userVisible** — ForgetPaneOwnedTicketIds() keys the erase with ctx.CacheBackendKeyCopy() read AT RETIREMENT TIME, but the entry was stored under whatever backend key was live when PublishOwnedTicketIds ran. SwapBackendIfTrackerChanged (TicketSyncService.cpp:665 -> SetCacheBackendKey) re-stamps a pane's key at runtime, so a pane that switched tracker kind leaves an orphan paneOwnedTicketIds_ entry under the OLD key. Nothing else erases it, and CollectTicketIdsRetainedByOtherContexts prefix-scans that namespace with no liveness check, so those ids pin cache rows against every sibling pane's stale sweep permanently (tickets_v2 rows never reclaimed; ghost rows keep resurfacing in siblings' namespace-wide reads). **Fix:** Erase by pane id across all backend keys at retirement (scan paneOwnedTicketIds_ for the '\n'+paneId suffix), or re-key/drop the pane's entry inside GridLiveContext::SetCacheBackendKey when the key changes.
- **#2024 (964a05d8) · `Source/Core/src/AppController_CatalogAndFieldEdit.cpp:100`** · **userVisible** — Non-atomic read-modify-write of the pane owned-id set: `owned` is snapshotted at line 64, then a full SQLite `Cache->GetAllTickets` read and a mutex acquisition happen before SetPaneOwnedTicketIds writes `owned + admitId` back at line 100. Any PublishOwnedTicketIds that lands in that window (sync-session finalize) is silently clobbered and the pane's recorded set reverts to the pre-sync ids — the next RefreshLocalData then filters the freshly-synced rows out of the grid and stops pinning them against a sibling's stale deletion. AppController.h:1206 explicitly documents this path as worker-invoked, so the write is not UI-thread-serialized by contract. **Fix:** Make the admit an atomic append under paneOwnedIdsMutex_ (e.g. an AddPaneOwnedTicketId(key, paneId, id) that re-reads the map entry inside the lock) instead of writing back a stale copied vector.
- **#2024 (964a05d8) · `Source/Core/src/AppController_CatalogAndFieldEdit.cpp:65`** · **userVisible** — The pane-scoping filter is skipped whenever the recorded set is empty, falling back to the whole shared namespace. That is not only the true cold-start case: RetireHiddenPaneContexts calls ForgetPaneOwnedTicketIds after the 30 s hidden grace, so a pane the user returns to gets a fresh context with an EMPTY recorded set and the bootstrap refresh repopulates its grid with every sibling pane's tickets until its own sync finishes — exactly the cross-pane row leak F2/F3 was meant to close. **Fix:** Distinguish 'never synced' from 'set forgotten' (e.g. keep a per-pane hasSyncedOnce flag or a tombstone entry) and render empty rather than the sibling union for a revived pane.

**LOW (1)**
- **#1950 (1401376b) · `Source/Core/src/Ui/SmatchetAboutUi.cpp:68`** · **userVisible** — The empty-value placeholder literal "unknown" is emitted straight into the InputText buffer, bypassing TranslateSource — every other chrome string in this TU is localized (and pinned by AboutLocalization.test.cpp), so a French user sees an untranslated "unknown" for any missing fact. **Fix:** Use SmatchetLocalization::TranslateSource("unknown") (and add the row to the localization table) for the placeholder.

### Internal debt — 57 MEDIUM + 104 LOW, indexed by file

All `userVisible:false`. Listed per file rather than per finding — the full problem + fix for every row below is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl), keyed by `pr` + `file` + `line`.

- `docs/self-improvement/categories/applied.md` — 3 MEDIUM, 11 LOW — #1947:2279, #1998:3637, #2006:4363, #2010:4747, #2012:5001, #2016:5057, #2016:5115, #2017:5165, #2017:5179, #2018:5196, #2018:5225, #2020:5259, #2025:5496, #2025:5498
- `.github/actions/cr-finding-gate/action.yml` — 2 MEDIUM, 4 LOW — #2004:131, #2004:150, #2004:152, #2004:469, #2004:470, #1977:518
- `docs/self-improvement/postmortems.md` — 6 LOW — #1985:68, #1961:139, #2010:173, #1961:176, #1944:259, #1944:270
- `agents/scripts/core/lib/review-ack.sh` — 2 MEDIUM, 2 LOW — #1970:50, #1964:126, #1964:129, #1964:169
- `docs/self-improvement/categories/process/2026-08-16-watcher-autoregister-bypasses-merge-consent.md` — 1 MEDIUM, 3 LOW — #2031:18, #2031:25, #2031:60, #2031:71
- `scripts/dev/setup-env.sh` — 2 MEDIUM, 2 LOW — #1946:49, #1946:156, #1946:204, #1946:326
- `scripts/dev/worktree.sh` — 3 MEDIUM, 1 LOW — #1958:172, #1958:219, #1958:266, #1958:297
- `tests/bats/msys_argv_switches.bats` — 3 MEDIUM, 1 LOW — #1963:39, #1963:90, #1963:97, #1963:117
- `agents/scripts/core/test-markdown-links.sh` — 1 MEDIUM, 2 LOW — #2028:373, #2028:419, #2028:455
- `agents/scripts/core/test-plan-claim-anchors.sh` — 1 MEDIUM, 2 LOW — #1999:459, #1999:704, #1999:710
- `docs/agent-rules/review-panels.md` — 1 MEDIUM, 2 LOW — #1980:8, #1978:27, #1978:104
- `docs/plans/autonomous-debug-live-evidence.md` — 2 MEDIUM, 1 LOW — #2032:50, #2032:86, #2032:104
- `scripts/common/unreal-batch.sh` — 2 MEDIUM, 1 LOW — #1965:41, #1965:45, #1965:49
- `scripts/dev/pre-ship.sh` — 2 MEDIUM, 1 LOW — #2027:300, #1974:352, #1974:626
- `scripts/dev/test-screenshot-diff.sh` — 1 MEDIUM, 2 LOW — #2023:159, #2023:232, #2023:384
- `.github/workflows/cr-finding-gate.yml` — 1 MEDIUM, 1 LOW — #1977:144, #1977:154
- `Source/Core/src/Ui/ImGuiHotkey.cpp` — 2 LOW — #2013:154, #2013:238
- `agents/scripts/core/postmortem-owed.sh` — 1 MEDIUM, 1 LOW — #1998:726, #2018:982
- `agents/scripts/core/work_item_lint.py` — 1 MEDIUM, 1 LOW — #1979:64, #1979:283
- `docs/plans/agentic-infra-audit-campaign-2026-06.md` — 2 LOW — #1956:267, #1956:276
- `docs/plans/preferences-ia-resegmentation-and-search.md` — 2 LOW — #1941:212, #1941:338
- `docs/self-improvement/categories/debt/2026-08-07-dock-node-id-slot-liveness-followups.md` — 2 LOW — #1984:8, #2020:58
- `docs/self-improvement/categories/tooling.md` — 1 MEDIUM, 1 LOW — #1972:11, #1972:11
- `docs/self-improvement/historical-review-findings.md` — 1 MEDIUM, 1 LOW — #1991:16, #1991:54
- `docs/work/closed/01-spawn-honors-timeout.md` — 2 LOW — #1982:8, #1982:14
- `scripts/dev/local/package-unreal-plugin-msvc.sh` — 1 MEDIUM, 1 LOW — #1959:28, #1959:118
- `scripts/dev/local/test-build-wrapper.sh` — 2 MEDIUM — #1955:101, #1955:353
- `scripts/dev/new-session.sh` — 2 LOW — #1958:32, #1958:57
- `tests/bats/bucket_lane_launch_smoke.bats` — 2 MEDIUM — #2023:200, #2023:255
- `tests/bats/cr_finding_gate.bats` — 2 MEDIUM — #2014:141, #1977:160
- `tests/bats/font_asset_resolve.bats` — 1 MEDIUM, 1 LOW — #1948:48, #1948:104
- `.github/workflows/build-and-test.yml` — 1 LOW — #2023:1146
- `CMakeLists.txt` — 1 LOW — #1954:565
- `Source/Core/include/Commands/CommandPaletteUi.h` — 1 LOW — #1952:40
- `Source/Core/include/Config/KeybindingsConfig.h` — 1 LOW — #2013:23
- `Source/Core/include/Persistence/SmatchetIcoDecode.h` — 1 LOW — #1954:27
- `Source/Core/include/Tracker/TrackerBackendKind.h` — 1 MEDIUM — #1989:15
- `Source/Core/include/Ui/SmatchetWindowExpand.h` — 1 MEDIUM — #1966:42
- `Source/Core/src/Diagnostics/BugReportService.cpp` — 1 LOW — #2005:86
- `Source/Core/src/SmatchetTicketChangeNotifications.cpp` — 1 LOW — #2024:72
- `Source/Core/src/Tracker/GitHubFixtureBackend.cpp` — 1 LOW — #2005:37
- `Source/Core/src/Tracker/LinearFixtureBackend.cpp` — 1 LOW — #2005:52
- `Source/Core/src/Ui/PreferencesFilter.cpp` — 1 LOW — #1989:59
- `Source/Core/src/Ui/SmatchetAboutUi.cpp` — 1 LOW — #1950:70
- `Source/Core/src/Ui/SmatchetAutocompleteUi.cpp` — 1 LOW — #1992:220
- `Source/Core/src/Ui/SmatchetHotkeyCapture.cpp` — 1 LOW — #2013:168
- `Source/Standalone/CliDispatch.cpp` — 1 LOW — #2022:255
- `Source/Standalone/CliExitCodes.cpp` — 1 LOW — #2022:43
- `Source/Standalone/CliSpawn.cpp` — 1 MEDIUM — #2022:300
- `agents/_shared/skills/address-review-feedback/SKILL.md` — 1 MEDIUM — #1987:86
- `agents/core/code-review.md` — 1 LOW — #2027:87
- `agents/scripts/core/archive-backlog-entry.sh` — 1 MEDIUM — #1998:393
- `agents/scripts/core/lib/resolve-py.sh` — 1 MEDIUM — #2019:59
- `agents/scripts/core/merge-gates.d/10-gate-filter.sh` — 1 MEDIUM — #2017:175
- `agents/scripts/core/merge-gates.sh` — 1 MEDIUM — #2006:419
- `agents/scripts/core/merge-watcher-install-autostart.ps1` — 1 LOW — #2007:210
- `agents/scripts/core/panel_verdicts.py` — 1 LOW — #1981:16
- `agents/scripts/core/record-review-verdict.sh` — 1 LOW — #2003:57
- `agents/scripts/core/review-ack.sh` — 1 LOW — #1970:158
- `agents/scripts/core/run-review.sh` — 1 LOW — #1979:397
- `agents/scripts/core/test-gate-selftests.sh` — 1 MEDIUM — #2002:60
- `agents/scripts/core/test-shell-lint.sh` — 1 LOW — #2019:483
- `agents/scripts/project/test-cr-finding-gate-bats.sh` — 1 MEDIUM — #1977:46
- `assets/fonts/README.md` — 1 LOW — #1948:28
- `cmake/SmatchetFontAssets.cmake` — 1 LOW — #1948:45
- `docs/CONTEXT.md` — 1 MEDIUM — #2032:122
- `docs/agent-rules/build.md` — 1 LOW — #2021:14
- `docs/agent-rules/cpp-rules.md` — 1 LOW — #2025:86
- `docs/agent-rules/merge-gates.md` — 1 LOW — #1996:152
- `docs/agent-rules/verifier-sidecar.md` — 1 MEDIUM — #1970:63
- `docs/agent-rules/work-items.md` — 1 MEDIUM — #1978:172
- `docs/design/separate-agents-repo.md` — 1 LOW — #1960:100
- `docs/harness/SETUP.md` — 1 LOW — #1960:79
- `docs/plans/pane-stale-delete-collision.md` — 1 LOW — #2024:54
- `docs/plans/cursor-vexp-coexistence.md` — 1 LOW — #1956:11
- `docs/plans/msvc-build-onboarding-hardening.md` — 1 LOW — #1960:77
- `docs/plans/window-expand-button.md` — 1 LOW — #1966:313
- `docs/self-improvement/categories/debt/2026-08-06-scenario-runner-ticks-twice-per-frame.md` — 1 LOW — #1962:1
- `docs/self-improvement/categories/infra/2026-08-05-merge-watcher-liveness-unmonitored.md` — 1 LOW — #2007:103
- `docs/self-improvement/categories/tooling/2026-08-05-dual-target-syntax-hook-vacuous-without-clang-preset.md` — 1 LOW — #1952:9
- `project.config.schema.json` — 1 LOW — #1955:38
- `scripts/dev/local/rebuild-testproject-plugin.sh` — 1 LOW — #1959:17
- `scripts/dev/lockfile.py` — 1 LOW — #1951:122
- `scripts/dev/run-with-procdump.sh` — 1 LOW — #1958:84
- `scripts/dev/test_work_item_lint.py` — 1 MEDIUM — #1979:474
- `scripts/dev/verify.sh` — 1 LOW — #1955:92
- `scripts/dev/with-msvc-env.sh` — 1 MEDIUM — #2021:65
- `scripts/git-hooks/pre-push` — 1 LOW — #2003:332
- `scripts/publish/release-github.sh` — 1 MEDIUM — #1957:218
- `scripts/publish/test-installer-smoke.sh` — 1 MEDIUM — #1957:135
- `tests/bats/archive_backlog_entry.bats` — 1 LOW — #1998:106
- `tests/ui/docked_tab_focus.test.cpp` — 1 LOW — #1962:131
- `tests/ui/prefs_schema_coverage.test.cpp` — 1 MEDIUM — #1941:163

**Clean (14, surviving lines read in full, no findings):** #2030, #2015, #2011, #2009, #2008, #2001, #2000, #1995, #1990, #1986, #1975, #1973, #1969, #1945.

**Fully superseded (7, no review surface):** #1997, #1988, #1976, #1971, #1968, #1953, #1949 — every introduced line was changed or removed by a later PR; excluded by construction.

## Batch 20-REDO — #1940–#1878 (60-PR full re-sweep, 2026-08-16) — SUPERSEDES Batch 20

Coverage: **60 PRs / 64 units — 38 with findings, 16 clean, 6 fully superseded, 0 errored, 0 died.** Net: **1 CRITICAL, 9 HIGH, 39 MEDIUM, 47 LOW** (96 findings, 13 `userVisible`). Survivor-filtered against `origin/develop` @ `3dc6695f`, with `--against origin/develop` passed explicitly on every extractor call. Reviewer model `code-review` (opus/high), 64/64 agents returned; ~3.16M tokens, ~38 min.

**This REPLACES Batch 20's result. Batch 20 reported 0 findings over 53 PRs; a full read of the same range found 96 over 60.** Two independent defects in that batch are corrected here.

**1 — Batch 20 was screened, not read.** It swept only the 2,882 surviving product-C++ lines with a 13-pattern hazard scan and left ~10,400 surviving lines (tests, scripts, agents, CI workflows, docs) unreviewed. Its own header said so and called the zero "a weaker claim". It was weaker than that: **the screen also cleared two real defects it had surfaced.** `SmatchetPlanDocViewerUi.cpp:254` was cleared because `future::get()` sits behind a `wait_for(0ms) != ready` guard — but that guard covers *readiness*, never *exceptions*; the call is still made before `loadInFlight` is cleared and without a `try/catch`, and the batch even noted the Lua sibling clears its flag first without drawing the conclusion. `LocalCacheManager.cpp:186` was cleared on "no UI TU calls `LocalCacheManager` — the two `Ui/` files that name it do so only in comments"; the reach is three hops, so grepping `Ui/` for the class name could not see it (`Ui/SmatchetCommentsModalUi.cpp:82` -> `AppController::UpdateCachedCommentCount`, whose own comment reads "Called on the UI thread from the modal's main-thread post-back" -> `UpdateTicket` -> `Cache->SaveTicket`). Both re-verified by hand against HEAD before writing this. The generalizable lesson: **a pattern screen finds sites; clearing a site needs call-chain and exception-path tracing, which a screen does not do.** Five candidates were recorded as "cleared on inspection" — that is positive evidence the method could not actually produce.

**2 — the frontier was never contiguous.** GitHub reports **60** PRs merged to `develop` in #1878-#1940; the `(#N)` squash-subject scrape that built Batch 20's work-list returns **53**. The 7 it cannot see — #1883, #1919, #1920, #1921, #1923, #1927, #1932 — all landed as true merge commits. Recovered here as 11 per-constituent units (blame attributes lines to a merge commit's constituents, never to the merge commit, so the merge sha yields a falsely-clean `FULLY SUPERSEDED`; the Batch 16 #1593 special is the precedent). Yield was small — 6 constituents fully superseded, 4 clean, 2 findings on #1883's `release.yml` — but the release-publishing pipeline had never been survivor-reviewed at all. Filed as [`categories/tooling/2026-08-16-historical-review-worklist-misses-merge-commit-prs.md`](categories/applied.md) (P1, recurrence of the Batch 13 #1439/#1577/#1593/#1597 class).

**13 `userVisible` findings are Issue candidates under ADR-0014 and are NOT yet filed** — held pending review rather than opened unreviewed.

### Actionable set — CRITICAL / HIGH / every `userVisible` finding (17)

Full problem + fix. Everything below this block is one-line; the complete structured set, fixes included, is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl).


**CRITICAL (1)**
- **#1903 (4c1f7e7d) · `Source/Core/src/TicketFieldEditor.cpp:1067`** · **userVisible** — HandleWorklogSave() is called straight from the ImGui render path (RenderTimeTrackingModal -> HandleWorklogSave, TicketFieldEditor.cpp:1226) and calls app.SubmitWorklog(), which synchronously does ConfigManager::Load() plus a blocking HTTP POST (backend->Collaboration()->AddWorklog). The whole UI freezes for the duration of the Jira round-trip with no spinner/progress cue — a Pillar-1 violation, and on a slow/hung tracker the app appears hung. **Fix:** Move the submit off the render path: kick the SubmitWorklog call into a background task (LaunchBackgroundTask/std::async like the sibling watcher/comment posters), keep an 'in-flight' flag in s_ActiveWorklogState that disables Save and draws a progress cue, and apply the VoidResult (close popup or set ErrorMsg) via PostToMainThread on completion.

**HIGH (9)**
- **#1881 (2966edc7) · `agents/scripts/core/test-agent-contract.sh:440`** — Check 15 fails OPEN on the case it exists to catch: `[[ -z "$hint_model" ]] && continue` skips any agent whose harness-hints claude-code model is missing, and the check never asserts that a top-level `model:` exists at all. Check 5 skips on the same condition (line 186), so an agent file with NO model keys passes every gate and silently inherits the opus-class session model — the exact regression this PR was written to prevent. The check's own header comment (lines 427-431) says "Both must exist and agree". **Fix:** Split the two cases: only `continue` when the agent legitimately has no claude-code hint block at all; when either key is present-but-partial, or when both are absent on a non-README agent, record a mismatch (e.g. `model_mismatch+=("$base: no model: key — agent will inherit the session model")`) instead of skipping.
- **#1885 (6094b058) · `scripts/dev/verifier-produce.py:178`** — extract_scalar scans EVERY character of the response text and returns on the first one that happens to fall in A-T, with no anchoring. Any preamble silently yields a wrong score instead of an error: "Score: B" returns 'S' -> 0.053 (near-worst) rather than B -> 0.947; "The answer" returns 'T' -> 0.0. Scalar mode is exactly the path used for backends prone to a short preamble, so candidates get silently mis-ranked with no failure signal. **Fix:** Anchor the letter parse: only accept the response when the stripped text is a single A-T letter (or the first token after stripping punctuation is one char in _LETTER_SET); otherwise fall through to the numeric parse and raise ProduceError if that fails too.
- **#1891 (0c68611b) · `scripts/dev/verifier-produce.py:269`** — is_degenerate() treats len(dist) < 2 as degenerate, but `dist` is not the raw top_logprobs — extract_logprobs() filters it down to A-T letter tokens only. A healthy, highly confident backend whose top-20 contains just one letter token (remaining slots being whitespace/punctuation/word-piece variants) yields len(dist)==1, so --strict aborts the entire run with "backend returned degenerate logprobs" on a perfectly good response. The DeepSeek recipe added in the same PR puts --strict in the copy-paste command, making this the default path. **Fix:** Only treat a single-letter dist as degenerate when the raw top_logprobs list itself was short/uninformative (e.g. pass the pre-filter token count into is_degenerate), or drop the len<2 rule and rely solely on the placeholder/flat-value checks.
- **#1894 (b472830e) · `Source/Core/src/Persistence/LocalCacheManager.cpp:186`** · **userVisible** — RunWriteTxnWithBusyRetry blocks the calling thread with std::this_thread::sleep_for between attempts, and each of the 5 attempts can additionally sit up to the armed busy_timeout (setBusyTimeout(5000) in ApplyWalPragmas) before SQLite returns BUSY. Worst-case SaveTicket/SaveTickets latency goes from ~5s to ~25s + 375ms of sleeps, with no total-deadline cap. This is not purely a background path: AppController::UpdateCachedCommentCount -> UpdateTicket -> Cache->SaveTicket is documented (AppController_CatalogAndFieldEdit.cpp:852) as "Called on the UI thread from the modal's main-thread post-back", so under real cache contention the retry loop stalls the frame pump with no progress cue. Each attempt also holds stmtMutex_ for its full BEGIN..COMMIT, serializing every other statement on the instance. **Fix:** Bound the whole retry by a wall-clock deadline (e.g. give up after ~500ms total) instead of only an attempt count, and/or lower the per-attempt busy_timeout while retrying; alternatively make the UI-thread caller (UpdateCachedCommentCount) route the cache write off the render thread so no sleep_for ever runs on the main thread.
- **#1902 (8e91dafb) · `.github/workflows/plan-lock-gate.yml:39`** — This Dependabot bump pinned actions/checkout to the full SHA 3d3c42e5aac5ba805825da76410c181273ba90b1 in all 28 other workflows, but here it wrote the mutable tag `uses: actions/checkout@v7.0.1`. Verified repo-wide: this is the ONLY unpinned third-party action in .github/workflows, and no gate enforces SHA pinning (test-workflow-yaml.sh has no pin check), so nothing will catch it. A moved/retagged v7.0.1 executes attacker-controlled code inside the plan-lock hard-net gate job. **Fix:** Replace with `uses: actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1` to match the other 28 workflows; optionally add a SHA-pin assertion to agents/scripts/core/test-workflow-yaml.sh so drift fails CI.
- **#1928 (08cdde44) · `Source/Core/src/Ui/SmatchetPlanDocViewerUi.cpp:238`** · **userVisible** — StartLoadSelected latches `s.loadInFlight = true;` BEFORE the `std::async` launch on line 239. `std::async` can throw (std::system_error when threads are exhausted, std::bad_alloc), and there is no try/catch — the throw escapes into the ImGui frame and, if caught anywhere upstream, leaves loadInFlight permanently true with an invalid loadFuture, so PollLoadResult early-outs forever and the plan-doc viewer never loads another document for the rest of the session. The sibling site added by this same PR (LuaConsolePlugin::KickScriptLoad, lines 305-326) explicitly documents and avoids exactly this ordering. **Fix:** Mirror KickScriptLoad: build the future into a local inside try/catch, LOG_ERROR + surface a message on failure, and only assign `s.loadFuture` / set `s.loadInFlight = true` after the launch succeeded.
- **#1928 (08cdde44) · `Source/Core/src/Ui/SmatchetPlanDocViewerUi.cpp:254`** · **userVisible** — PollLoadResult calls `s.loadFuture.get()` (line 254) BEFORE clearing `s.loadInFlight` (line 255) and without a try/catch. A worker exception (bad_alloc on the up-to-1 MiB buffer, an ifstream exception) is rethrown here on the render thread: the future is consumed but loadInFlight stays latched true, permanently wedging the viewer. LuaConsolePlugin::PollScriptLoad (lines 365-385) clears its flag before get() and catches, with a comment naming this precise hazard; the viewer was not given the same treatment. **Fix:** Clear `s.loadInFlight = false;` before `get()`, and wrap the `get()` in `try { ... } catch (const std::exception& ex) { LOG_ERROR(...); s.body = <error text>; return; }`.
- **#1928 (08cdde44) · `Source/Plugins/LuaConsole/LuaConsolePlugin.cpp:397`** · **userVisible** — In PollScriptLoad the `if (result.name != selectedScriptName_) return;` bail leaves the editor blank (StartLoadSelectedScriptIntoEditor blanked it and re-baselined diskSnapshot_ onto the blank) with scriptLoadInFlight_ false and scriptLoadRefusedReason_ empty (KickScriptLoad cleared it) — so SaveCurrentScript's two blank-buffer guards (lines 432 and 439) are both open. Reachable: select A -> read kicked; RefreshScriptList/SyncSelectionToList clears the selection because A vanished from disk; result A lands and is dropped here; a later SyncSelectionToList tick auto-selects the first script B; Save then writes the empty buffer over B, truncating a real script. Every other non-applying outcome in this function (TooLarge, worker throw, launch failure) sets scriptLoadRefusedReason_ for exactly this reason. **Fix:** On the name-mismatch bail, set `scriptLoadRefusedReason_` (e.g. "The script never loaded — reselect it before saving.") and clear reloadNoticeName_, so Save stays gated while the editor holds a blank buffer that matches no loaded file.
- **#1935 (ec7321cf) · `Source/Core/src/Tracker/TrackerSetupPure.cpp:71`** · **userVisible** — ApplyVerifiedSaveUnlock is documented as the FIRST-RUN unlock but has no first-run condition — it fires on any session where ReadOnlyMode is true and the pin matches. A veteran (BackendHasBeenReachable already true) who ticks "Read-only mode" (SmatchetPreferencesUi.cpp:289 writes d.cfg directly), presses Test connection (green -> pin set), then Save & Sync has their deliberate write-protection silently cleared, with only a LOG_INFO and no UI cue. The one-shot pin consumption (a4133112) only closed the re-enable-AFTER-save ordering, not enable-then-probe-then-save. **Fix:** Gate on actual first-run: add `|| cfg.BackendHasBeenReachable` to the early-return guard so the unlock can only fire on an install that has never latched reachability; add a bucket-A case for the veteran-enables-read-only path.

**MEDIUM (5)**
- **#1879 (2d347dbf) · `Source/Core/src/TicketGridSortPure.cpp:99`** · **userVisible** — CompareNumericValues' double path accepts NaN: strtod parses "nan"/"NaN" (and "inf") as a whole-string match, so for a "number"-typed column with two NaN cells `da != db` is true and `(da < db)` is false, returning +1 for BOTH Compare(a,b) and Compare(b,a). That comparator is fed straight into std::stable_sort in Source/Core/src/Ui/SmatchetActiveProjectGridTable.cpp:205, violating strict weak ordering (UB / nondeterministic grid order). **Fix:** In ParseWholeDouble, reject non-finite results (return false unless std::isfinite(out)); in CompareNumericValues decide with `if (da < db) return -1; if (db < da) return 1; return 0;` instead of `da != db`.
- **#1879 (2d347dbf) · `Source/Core/src/TicketGridSortPure.cpp:165`** · **userVisible** — The date-like word heuristic `idLower.find("time") != npos` matches every time-tracking id the same file deliberately special-cases (timespent, timeestimate, timeoriginalestimate, aggregate*), so IsTrackerDateOrDateTimeField returns true for duration columns. Callers then treat them as dates: TicketGridModel.cpp:204 sets IsDateLike, and SmatchetGridUiSupport.cpp:359 routes copy through DisplayValueForTrackerDateField for a raw seconds value. **Fix:** Short-circuit at the top of IsTrackerDateOrDateTimeField with `if (kTimeTrackingFieldIds.count(fieldId)) return false;` (the set is already file-local), mirroring the ordering CompareFieldValuesForSort already uses.
- **#1896 (50352045) · `Source/Core/include/Tracker/CollaborationPreconditionPure.h:58`** · **userVisible** — CollaborationErrorToVoidResult maps a failing TrackerError with an empty Detail to VoidResult::Err("") (the PR's own test at CollaborationPreconditionPure.test.cpp:108 pins this). Downstream the empty message is indistinguishable from success: the watch-self caller in Source/Core/src/Tracker/TrackerGridFieldDisplay.cpp:232-233 encodes success as an empty std::string (`r.has_value() ? std::string() : r.error()`) and the tooltip at line 242 only reports failure when `!watchSelfError.empty()`, so a backend error with no Detail is silently swallowed and the user believes the watch succeeded. **Fix:** In CollaborationErrorToVoidResult, fall back to a non-empty message when err.Detail is empty, e.g. `return VoidResult::Err(err.Detail.empty() ? std::string("Tracker collaboration request failed.") : err.Detail);` (and update the empty-Detail test to assert the fallback text). Same treatment for the read-side CollaborationResultToResult mapping.
- **#1903 (4c1f7e7d) · `Source/Core/src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp:103`** · **userVisible** — ticket.add_worklog does not validate the 'seconds' arg. args.value("seconds", 0) defaults to 0 when the caller omits it, and a negative value is also accepted; the formatter then falls to the final branch and submits timeSpent="0s" (or "-30s") to the tracker, producing an opaque backend rejection instead of a clear argument error. The formatter also silently drops the seconds remainder (e.g. 3630s -> "1h", 90s handled but 3690s -> "1h 1m" loses 30s). **Fix:** Reject non-positive seconds up front with CommandResult::Failure(ErrorCode::InvalidArgument, "seconds must be > 0"), and either append the "%ds" remainder to the h/m string or document the truncation to minute granularity.
- **#1937 (fce0951c) · `Source/Core/src/Ui/SmatchetAboutUi.cpp:456`** · **userVisible** — The dismissal guard calls raw `::ImGui::IsPopupOpen(kAboutPopupId, ...)` while the open/begin calls two lines earlier go through the localized shim (`ImGui` is #defined to SmatchetLocalizedImGui, whose OpenPopup/BeginPopupModal run WindowTitleFromSource). `kAboutPopupId` == "About Smatchet" has a catalog entry ({"window.about", "About Smatchet", "À propos de Smatchet"}), so under a non-English locale the popup is registered under the translated ID and this raw lookup hashes the English literal — it returns false unconditionally. The very protection the adjacent comment describes (do not clear state when a deeper popup owns the frame) is therefore dead in that locale: showAbout is cleared and the cached snapshot released while the modal is still open. **Fix:** Route it through the shim like its siblings — `ImGui::IsPopupOpen(kAboutPopupId, ImGuiPopupFlags_AnyPopupLevel)` (adding an IsPopupOpen forwarder to SmatchetLocalizedImGui.h that applies WindowTitleFromSource), or compare against `::ImGui::GetID(SmatchetLocalization::WindowTitleFromSource(kAboutPopupId))`.

**LOW (2)**
- **#1904 (1af13407) · `Source/Core/src/Ui/AnnotateAnalysisUi_Modals.cpp:271`** · **userVisible** — The Result-unpack here takes `gerr = r.error()` with no empty-message fallback, unlike the two sibling sites this same PR added in SmatchetUserInfoUi.cpp (lines 266/294, which use `r.error().empty() ? "Group lookup failed." : r.error()`). The PR's own seam test (CollaborationPreconditionPure.test.cpp:139) asserts a backend error with an empty Detail still maps to an Err, so gerr can legitimately be empty; the post-back then guards with `if (State().profileGroups.empty() && !gerr.empty())`, so that failure renders as an empty group list with no error shown — a silent failure in the user-profile modal. **Fix:** Mirror the sibling sites: `gerr = r.error().empty() ? "Group lookup failed." : r.error();`
- **#1905 (bc1c5030) · `Source/Core/src/AppController_CatalogAndFieldEdit.cpp:784`** · **userVisible** — SearchUsersByQuery's backend-absent error is hardcoded to "Jira backend is not initialized." while its two siblings introduced by the same change (FetchIssueWatchers L715, FetchIssueVotes L762) say "Tracker backend is not initialized.". Smatchet supports Linear/GitHub backends, so a non-Jira user hitting this path (users.search command, JQL autocomplete, annotate assign resolve) sees a wrong tracker name. **Fix:** Change the L784 message to "Tracker backend is not initialized." to match the sibling reads (and update any test pinning the literal).

### Internal debt — 34 MEDIUM + 45 LOW, indexed by file

All `userVisible:false`. Listed per file rather than per finding — the full problem + fix for every row below is in [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl), keyed by `pr` + `file` + `line`.

- `docs/plans/refactor-quickwins-parser-lua-service.md` — 4 MEDIUM, 2 LOW — #1898:27, #1898:28, #1898:29, #1898:30, #1898:39, #1898:40
- `scripts/dev/verifier-produce.py` — 2 MEDIUM, 4 LOW — #1885:161, #1885:189, #1885:205, #1891:274, #1891:520, #1887:521
- `scripts/dev/verifier-calibrate.py` — 3 MEDIUM, 2 LOW — #1887:95, #1887:108, #1887:201, #1887:356, #1887:383
- `docs/plans/duration-parser-unification.md` — 3 MEDIUM, 1 LOW — #1913:34, #1913:44, #1913:46, #1913:60
- `docs/self-improvement/postmortems.md` — 1 MEDIUM, 3 LOW — #1929:286, #1929:286, #1931:286, #1931:292
- `.github/workflows/release.yml` — 1 MEDIUM, 2 LOW — #1883:143, #1883:174, #1930:195
- `docs/plans/py-probe-exec-validation-gate.md` — 1 MEDIUM, 2 LOW — #1939:3, #1939:53, #1939:191
- `scripts/dev/verifier-endpoint.py` — 2 MEDIUM, 1 LOW — #1889:177, #1889:186, #1889:286
- `scripts/dev/verifier-sidecar.py` — 1 MEDIUM, 2 LOW — #1884:9, #1884:143, #1884:537
- `tests/ui/ai_prefs_autosave_flow.test.cpp` — 2 MEDIUM, 1 LOW — #1888:270, #1888:304, #1888:318
- `Source/Plugins/Mcp/McpPlugin.cpp` — 1 MEDIUM, 1 LOW — #1893:963, #1893:999
- `agents/scripts/core/small_helper_audit.py` — 1 MEDIUM, 1 LOW — #1914:101, #1914:101
- `agents/scripts/core/test-agent-contract.sh` — 2 MEDIUM — #1938:72, #1881:439
- `agents/scripts/core/test-shell-lint.sh` — 1 MEDIUM, 1 LOW — #1939:462, #1939:465
- `tests/Core/AboutInfo.test.cpp` — 1 MEDIUM, 1 LOW — #1937:141, #1937:172
- `.github/workflows/tsan-linux-nightly.yml` — 1 LOW — #1886:92
- `PRIVACY.md` — 1 MEDIUM — #1916:45
- `QUICKSTART.md` — 1 MEDIUM — #1933:3
- `README.md` — 1 LOW — #1912:30
- `Source/Core/src/AttachmentAppUpdateService.cpp` — 1 LOW — #1911:159
- `Source/Core/src/TicketGridSortPure.cpp` — 1 LOW — #1879:33
- `Source/Core/src/Tracker/TrackerSetupPure.cpp` — 1 LOW — #1935:20
- `agents/_shared/skills/git-cleanup-procedures/SKILL.md` — 1 MEDIUM — #1881:160
- `agents/scripts/core/dead_export_audit.py` — 1 LOW — #1914:151
- `agents/scripts/core/issue-sweep.sh` — 1 MEDIUM — #1936:62
- `agents/scripts/core/test-markdown-links.sh` — 1 LOW — #1914:44
- `agents/scripts/project/migrate-bugs-to-issues.sh` — 1 MEDIUM — #1936:38
- `agents/scripts/project/test-about-buildinfo-bats.sh` — 1 LOW — #1937:45
- `docs/agent-rules/verifier-sidecar.md` — 1 LOW — #1884:3
- `docs/plans/build-quality-velocity-hardening.md` — 1 LOW — #1908:239
- `docs/plans/about-dialog-help-menu.md` — 1 LOW — #1937:42
- `docs/plans/gate-blind-spot-sweep.md` — 1 LOW — #1917:59
- `docs/self-improvement/categories/applied.md` — 1 LOW — #1886:15
- `docs/self-improvement/categories/tooling/2026-08-04-gate-scripts-resolve-only-python-probes.md` — 1 MEDIUM — #1940:26
- `docs/self-improvement/historical-review-findings.md` — 1 MEDIUM — #1878:378
- `scripts/dev/test-mutation-smoke.sh` — 1 LOW — #1886:3
- `tests/bats/capture_intent.bats` — 1 LOW — #1924:375
- `tests/bats/fail_open_gate_cluster.bats` — 1 MEDIUM — #1936:33
- `tests/bats/lint_rules.bats` — 1 LOW — #1936:36
- `tests/bats/verifier_endpoint.bats` — 1 LOW — #1889:67
- `tests/bats/verifier_produce.bats` — 1 LOW — #1885:78
- `tests/ui/mcp_resources.test.cpp` — 1 LOW — #1893:158
- `tests/ui/tracker_first_run_setup.test.cpp` — 1 LOW — #1935:110
- `tools/repo-health/generate.py` — 1 LOW — #1917:90

**Clean (16, surviving lines read in full, no findings):** #1926, #1923, #1921, #1920, #1910, #1909, #1907, #1906, #1901, #1900, #1899, #1895, #1892, #1890, #1882, #1880.

**Fully superseded (6, no review surface):** #1934, #1932, #1927, #1922, #1919, #1918 — every introduced line was changed or removed by a later PR; excluded by construction.

## Batch 20 (SCREENED) — #1940–#1878 (53-PR sweep, 2026-08-08) — ⚠️ SUPERSEDED

> **⚠️ SUPERSEDED 2026-08-16 by § Batch 20-REDO above. Do not cite this batch's zero or its
> coverage claim.** Both were wrong, independently: (a) the pass was a 13-pattern hazard *screen*
> over product-C++ survivors only, and a full agent read of the same range found **96 findings**
> (1 CRITICAL, 9 HIGH) — the screen additionally *cleared* two real defects it had surfaced
> (`SmatchetPlanDocViewerUi.cpp:254`, `LocalCacheManager.cpp:186`), so its "cleared on inspection"
> list is not evidence; (b) the range holds **60** merged PRs, not 53 — the `(#N)` squash-subject
> scrape cannot see a true merge commit, so #1883/#1919/#1920/#1921/#1923/#1927/#1932 never entered
> the work-list and the "contiguous" claim below was false when written. Kept unedited as the record
> of what was claimed; the corrected result is the REDO section.

Coverage: **53 reviewed — 0 with findings, 51 clean, 2 fully superseded, 0 errored.** Net: **0 CRITICAL, 0 HIGH, 0 MEDIUM, 0 LOW.** Closes the gap Batch 19 left: everything merged after #1876 up to #1940, joining this run to the targeted pass above. **The frontier is now #1–#1940 contiguous; the next sweep resumes from #1941.** Survivor-filtered against `origin/develop` @ `c00197d4`, with the extractor's review-ref bug fixed (see the caveat below) and `--against origin/develop` passed explicitly.

**Supersede rate 19%** (~3,200 of 16,442 introduced lines gone), against ~0% for the newest-30 slice in the pass above. These PRs are 3–4 weeks old (2026-07-15 → 08-04), which is the age at which the blame-survivor filter starts doing real work. Worth remembering when choosing the next slice: **age, not count.**

> **Method differs from Batches 13–19 — read this before trusting the zero.** Those batches ran a
> `code-review` agent (opus/high) over every surviving hunk. This one was **screened, not fully
> read**: all 53 digests were extracted, the 2,882 surviving **product-C++** lines were swept with a
> 13-pattern hazard scan (raw `new`, empty `catch(...)`, bare `json::parse`, C string functions,
> `[i±1]` index math, `.size()-1`, unchecked `front()`/`back()`/`->second`, unguarded
> `future::get()`, `detach`, `sleep_for`, unterminated hex escapes, `.at()`), every hit was then
> read in full context, and `TicketGridSortPure.cpp` was read end-to-end as the highest-risk unit.
> The other ~10,400 surviving lines (tests, scripts, agents, docs) were **not** reviewed. So this
> batch's zero means "no defect of the screened classes in product C++", which is a weaker claim
> than Batch 19's. The frontier advances anyway — but a future reader wanting Batch-19-grade
> assurance over #1878–#1940 should re-run the full agent pass rather than read this as equivalent.

**Five candidates surfaced by the scan, all cleared on inspection** (recorded so the next screen does not re-flag them):
- `SmatchetPlanDocViewerUi.cpp:254` and `LuaConsolePlugin.cpp:371` — `future::get()` in UI paths, the Pillar-2 shape. Both are correctly preceded by `wait_for(0ms) != ready → return`; the Lua one additionally clears `scriptLoadInFlight_` **before** `get()` so a worker exception cannot latch the flag and wedge Save for the session.
- `LocalCacheManager.cpp:186` — `sleep_for` backoff inside the SQLite busy-retry. The `lock_guard` scope ends before the sleep (a contending writer never sleeps holding the mutex), and no UI TU calls `LocalCacheManager` — the two `Ui/` files that name it do so only in comments.
- `AboutInfo.cpp:105-106` — `line[line.size() - 1]` guarded by `!line.empty()` on the same condition.
- `AppController_LocalCacheDb.cpp:135` — `raw-new` false positive; the match is the words "new database" inside an error string.

**Clean (51, surviving lines screened, no findings):** #1940, #1939, #1938, #1937, #1936, #1935, #1934, #1933, #1931, #1930, #1929, #1928, #1926, #1924, #1917, #1916, #1914, #1913, #1912, #1911, #1910, #1909, #1908, #1907, #1906, #1905, #1904, #1903, #1902, #1901, #1900, #1899, #1898, #1896, #1895, #1894, #1893, #1892, #1891, #1890, #1889, #1888, #1887, #1886, #1885, #1884, #1882, #1881, #1880, #1879, #1878.

**Fully superseded (2, no review surface):** #1922, #1918 — every introduced line was changed or removed by a later PR; excluded by construction.

## Reconcile + targeted pass (2026-08-08) — NOT a batch; the frontier is unchanged

**Reconcile.** `historical-review-ledger-reconcile.sh --reconcile` over the 18 still-open rows
(~11 unique PRs; several are listed in both a batch section and the sweep-status section):
**0 of 18 flagged as likely superseded.** Unlike the 2026-07-10 pass, the probes found nothing to
drop and no manual re-verification was performed, so every open finding stays open. This section
exists partly to reset the 14-day staleness nudge with an honest dated result.
_(⚠ Corrected 2026-10-23: those 18 rows were not open. They came from the two retained audit-trail
blocks whose findings were all fixed by 2026-07-10; see the 2026-10-23 reconcile at the top.)_

**Targeted pass — deliberately NOT numbered as a batch.** This session reviewed the surviving
product C++ of **4 PRs only** (#1941, #1952, #1954, #1962 — the code-bearing commits in the newest
~30 on develop), ~3,000 of their 3,614 `Source/` survivor lines. It is not a contiguous sweep and
**does not advance the frontier**: Batch 19 ended at #1876 and the lowest PR touched here is #1941,
so **#1877–#1940 (~60 PRs) remains entirely unswept and the next sweep still resumes from #1877.**
Recording it here so the coverage claim is not overstated by a later reader.

Also worth knowing: the newest-30 slice yielded a **~0% supersede rate** — 30 PRs is about 48 hours
at this repo's merge velocity, so the blame-survivor filter had nothing to subtract and the pass
degraded into an ordinary re-review. Age, not count, is what makes the technique pay.

### MEDIUM (2) — both FIXED, shipped in #1989 (`c00197d4`)
- **#1941 (c7fb2236) · `Source/Core/src/Ui/SmatchetPreferencesUi.cpp:262`** — `TrackerBackendIndexFromBuf` documented itself as a "defensive case-insensitive match" for hand-edited `smatchet_config.json` but matched exactly two spellings per backend (`"GitHub" || "github"`). `"Github"` matched neither and fell through to the Jira default, so Preferences drew the **Jira** credential rows while `DefaultTrackerBackendFactory` — always properly lowercased — built a `GitHubClient` from the same value; the user edits Jira fields against a GitHub backend with nothing on screen saying so. `userVisible:true`. Fixed by moving the mapping to one shared `Tracker/TrackerBackendKind.h` over the canonical `ToLowerAsciiCopy`, so the UI and the factory cannot diverge again.
- **#1941 (c7fb2236) · `Source/Core/src/Ui/PreferencesFilter.cpp:25`** — the search haystack is built from `TranslateSource` output (translated text) but folded with an ASCII-only lowercase, so `É` (`C3 89`) and `é` (`C3 A9`) stayed unequal and typing `PRÉ` never matched `préférences` in the French UI the search exists to serve. `userVisible:true`. Fixed: `ToLowerAscii` → `ToLowerFold`, additionally folding the Latin-1 Supplement letters (flat `+0x20` on the trail byte; `U+00D7` excluded). Stops at Latin-1 on purpose — Latin Extended-A needs real case tables.

### LOW (2) — open, not filed
- **#1941 (c7fb2236) · `Source/Core/src/Ui/SmatchetAutocompleteUi.cpp:284`** — `d.cfg.TrackerType == "Plane"` is the same exact-match-on-hand-editable-config class as the MEDIUM above; a config saying `"plane"` skips the guard and lets the async user-search path run for a backend that does not support it. Wasted async work, not corruption. Left unfixed deliberately: different subsystem, async behaviour not exercisable in the review container.
- **#1954 (1f4a6b74) · `Source/Core/src/Ui/SmatchetAboutIcon.cpp:31`** — `g_aboutIconFailed` latches on *any* failure, justified by "if they fail once they fail every frame". True of the decode; **not** of the upload, which can fail on `!RendererHasTextures()` — an environmental backend flag. One early call latches a glyph-only About icon for the whole session. Unlikely to fire (the flag is set at backend init, long before a user opens About).

**Reviewed clean (surviving lines read, no findings):** `SmatchetIcoDecode.cpp` (binary parser — every bound traced), `SmatchetImageTextureCache.cpp` (a suspected Pillar-3 race was disproved: every caller is a UI-thread draw path and the async icon route hops back via `PostToMainThread` so the upload stays UI-thread-only), `PreferencesSchema.cpp`, `ScenarioCaptureQuiesce.cpp`, `SmatchetPreferencesUi_Templates.cpp` (all six reorder/delete loops correctly bounded), `SmatchetPreferencesUi_Shell.cpp`, `SmatchetPreferencesUi_General.cpp` (`readlink`/`GetModuleFileNameA` correct on all three platforms; the `fork`/`setsid`/`execl` child touches only async-signal-safe calls), `SmatchetAboutUi.cpp`.

**Not reviewed (same slice, ~600 lines):** the draw bodies of `_Local`, `_Assistant`, `_Whisper`, `_QuickCreate`, and two headers — the same filter-gated shape cleared four times above.

### Tooling: the extractor was reviewing against the wrong baseline
Found by *running* the sweep; both fixed in #1987 (`34526b5c`).
`historical-review-survivors.sh` resolved its review ref via `git rev-parse --abbrev-ref origin/HEAD`, which **echoes its unresolvable argument on stdout while exiting 128**. The `origin/develop` fallback was guarded on that string being empty, so it was skipped and `REVIEW_REF` fell through to **local HEAD** — the stale-baseline case the surrounding comment calls CRITICAL, because a line a newer PR already fixed is absent from a behind-by-N tree and **reappears as a false survivor**. The "local HEAD is behind" warning is gated on `REVIEW_REF != HEAD`, so it never printed. Any clone without `origin/HEAD` set (`git remote add` + fetch — how the remote-session clone is built) was affected. Separately, binary files were emitted as reviewable: a golden PNG scored **1173 surviving "lines"** and outranked every source file, and totals could read alive > introduced.

> **Open question for whoever runs the next batch:** if Batches 13–19 were produced in a clone
> without `origin/HEAD` set, their survivor sets may contain false survivors — findings against
> lines a later PR had already fixed. Nothing here proves that happened; the runs may well have had
> `origin/HEAD` (a plain `git clone` sets it). Worth confirming before trusting a spot-check that
> contradicts one of those batches, and worth passing `--against origin/develop` explicitly from now
> on regardless.

## Remediation pass (2026-07-12) — Batch 17's 4 findings, all fixed

The 4 findings from the latest sweep (Batch 17, #1737–#1696) — all `userVisible:false`,
backlog-only until now — are fixed on develop, each with non-vacuous coverage where a
gate/behaviour is involved (reverting the fix fails the new test):

- **#1698** (MEDIUM) `scripts/dev/mutation-smoke.sh` — a zero-scorable run under **`--gate`**
  now **fails closed** (exit 1) instead of green: `--gate` is the explicit opt-in to blocking
  (the nightly TSan lane runs `--gate --floor 80`), so a run where every guard mutant landed in
  a FILE-MISSING/SPEC-ERROR/BUILD_FAIL bucket verified zero assertion strength and must not pass.
  The **non-gate advisory** pilot path stays exit-0 (`fail-open-ok:` retained, slice-F scope).
  Two new bats cases lock both halves (`tests/bats/mutation_smoke.bats`: gate→exit 1, non-gate→exit 0).
- **#1732** (LOW) `Source/Core/src/Ui/AdfToMarkdown.cpp` — `EmitAdfCodeBlock` no longer copies the
  whole accumulated `s.out.str()` per code block (O(blocks × total-output) quadratic); it tracks the
  last emitted char locally (O(1) per block). New doctest covers the multi-node newline-terminated
  branch (`tests/Core/MarkdownConvertAdf.test.cpp`).
- **#1728** (LOW) `docs/plans/shipped/god-file-splits.md` — the 5 broken `../<slug>.md` sibling links
  now point to each target's real home (`appcontroller-clusters-followup.md` moved to `shipped/`
  since the finding → same-dir; `build-quality-velocity-hardening.md` + `testing-surface-roadmap.md`
  are in `active/` → `../active/…`). `test-plan-ref-integrity` green (195/195).
- **#1722** (LOW) `docs/plans/shipped/appcontroller-fan-in-phase6-dissolution.md` — the Phase 5
  successor ref now cites `docs/plans/shipped/appcontroller-fan-in-phase5-facets.md`.

The historical-review **open list is again empty** — every documented finding through Batch 17 is
resolved. (Next sweep still resumes from #1738; the #1738–#1798 range is not yet survivor-swept.)

## Remediation pass (2026-07-10) — the 7 open findings, all fixed

All 7 findings the reconcile pass (below) re-verified STILL OPEN are now fixed on
develop, each with non-vacuous test coverage (reverting the fix fails the new
test/selftest):

- **#1116 + #789** — `pre-ship.sh` now resolves a WORKING python (execution-probed,
  not bare `command -v`) and **fails closed** on strict-zone detection when none is
  found; comment-audit / md-lint route through the resolver. New `--selftest` case
  locks the fail-closed-on-no-python path. → **PR #1733**.
- **#329 + #80 + #77** — the three `test-*.sh` gate wrappers: the perf-marker leak
  gate scans REGENERATED content (not the stale committed doc); theme-syntax gains a
  zero-assertion guard; views-reorder gains a zero-test guard and drops the dead
  `extract()`. Each locked by a new `--selftest` (`test-gate-selftests` now enrolls
  64 scripts). → **PR #1734** (a CodeRabbit finding — a regen failure passing green —
  fixed in the same PR).
- **#784 + #807** — `postmortem-owed.sh` dedup now splits slash-joined PR trailers
  (new bats case, 35 tests); README build-script path corrected to
  `scripts/dev/local/build_and_run.ps1` and the false auto-vcvars claim replaced with
  the accurate `cl.exe`-on-PATH requirement. → **PR #1736**.

The historical-review **open list is now empty** (Batches 1–12 below retain the ~25
MEDIUM + ~60 LOW advisory doc-drift residue — "verify on demand", non-actioned).

## Reconcile / re-verification pass (2026-07-10)

Ran `historical-review-ledger-reconcile.sh --reconcile` (0/11 flagged by the
coarse probes) **then manually re-verified every one of the 11 STILL-OPEN
findings from the 2026-06-20 pass against `origin/develop` by reading the cited
code at HEAD** — because the automated probes are conservative (they never
flagged the 4 below, yet all 4 are genuinely resolved). **Of 11: 4 now DONE, 7
still open.**

**Newly resolved since 2026-06-20 (drop from the open list):**
- **#1138 / #1158 / #1049** (the 3 user-visible defects elevated to GitHub
  Issues) — **Issues #1457 / #1458 / #1459 are all CLOSED (COMPLETED)**. The
  `gridContexts_` map race, the `pane.new` un-credentialed duplicate-spawn, and
  the annotate day→CL re-fire UI freeze are fixed on develop.
- **#919** (HIGH) `merge_watcher.bats` — **DONE**. The broken `case "$2 $3"`
  bash-stub `handle_pass` tests were rewritten to Python monkeypatch
  (`squash_merge_pr` → `ENQUEUED_SENTINEL`); the enqueue + immediate-merge
  queue-safety paths now genuinely run (was Windows-unresolvable/skipped).

**Was open at 2026-07-10 — all 7 since FIXED (#1733, #1734, #1736)** (all HIGH,
internal gate/test/doc debt; no product defect → backlog, not Issues):
_(⚠ ALL 7 now FIXED — see the "Remediation pass (2026-07-10)" section above; PRs
#1733 / #1734 / #1736. Retained here for the audit trail.)_
- **#1116** `scripts/dev/pre-ship.sh:~292` — strict-zone detection uses bare
  `command -v python3` (not the `resolve_python` resolver in
  `agents/scripts/project/lint-rules.d/00-common.sh`) and swallows failure via
  `|| true`, so the Windows `python3` App-Execution-Alias stub (exit-49) leaves
  `$review_strict_zones` empty → a strict-zone diff N/A-passes the review gate.
- **#789** `scripts/dev/pre-ship.sh:~227,~239` — `comment_audit.py` + `md_lint.py`
  still invoked via bare `python3`, ignoring the repo python resolver.
- **#329** `test-perf-marker-inventory.sh:~30` — leak gate greps the committed
  `docs/perf/MARKER_INVENTORY.md`; the `--check` regen output is echoed but never
  compared, so un-regenerated drift is invisible.
- **#80** `test-theme-syntax-colors.sh:~57` — fails only on `FAILED > 0`; a run
  with zero total assertions (vanished suite) exits 0 (green).
- **#77** `test-ui-views-columns-reorder.sh:~63` — no zero-test guard (PASSED=0,
  FAILED=0 passes) **and** a dead `extract()` helper (:~27) never invoked.
- **#784** `agents/scripts/core/postmortem-owed.sh:~221` — `has_entry` dedup regex
  `[,[:space:]]#$1([^0-9]|$)` splits commas/space but not `/` → slash-joined PR
  trailers (`#906/#907/#908`) re-flag every SessionStart.
- **#807** `README.md:~70,~104` — references `scripts/dev/build_and_run.ps1` (the
  script now lives at `scripts/dev/local/build_and_run.ps1`) + overstates
  auto-vcvars bootstrap (`with-msvc.ps1` not invoked by the main path).

## Verification pass (2026-06-20)

Fresh **live-tree re-verification** of every CRITICAL + HIGH finding (plus the
user-visible MEDIUMs and the 2026-06-08 remediation-log "FIXED" claims) against
`origin/develop` — because survivor batches are point-in-time snapshots and a
week of merges silently closed most of the old priority list. Each verdict below
comes from reading the cited code at HEAD, not the batch text. **Of 4 CRITICAL +
22 HIGH: 15 DONE, 10 NOT DONE, 1 PARTIAL.** The 3 still-open **user-visible**
defects were elevated to GitHub Issues per ADR-0014.

**Fixed since logged (no longer actionable) — re-confirmed at develop:**
- **CRITICAL (4/4):** #86 (`test-build-warnings.sh` now greps MSVC `C4101/4189/4505`
  alongside the GCC `[-Wunused-]` tag), #565 (`PersistAnnotateCfg`), #611
  (`LaunchBackgroundTask`), #761 (`std::async` + non-blocking poll).
- **HIGH:** #892 / #767 (snapshot-on-open), #732 (`MarkPrefsDirty`), #854 (rebuild
  via `BuildFieldPayload`), #671 (`PostAppQuitBestEffort`), #948 (migration moved
  post-`InitBackends` with the resolved live key), #430 (`os.walk` recursion),
  #834 (dir-anchored excludes), #918 (strip-and-classify; `--selftest` passes),
  #519 (404-only → fail-closed), #513 (zero-test guard), #452 ×4 drivers (zero-test
  guards added).
- **MEDIUM:** #670 (global two-pass `FindJiraTransitionId`), #975 (kick-time
  context captured by pointer), #524 (full-body actionable-count parse).

**Was open at 2026-06-20 — all since resolved (see the 2026-07-10 passes above):**
_(⚠ SUPERSEDED by the 2026-07-10 reconcile pass above: #1138/#1158/#1049 and
#919 are now DONE; the live open list is the 7 findings in that newer section.)_

_Product / user-visible → filed as GitHub Issues (ADR-0014):_
- **#1138** (HIGH) `AppController_CatalogAndFieldEdit.cpp:2052` — `gridContexts_`
  map-container data race (worker `find` vs UI-thread `erase`; only per-context
  mutexes, no map mutex) → **Issue #1457**.
- **#1158** (HIGH) `PaneCommands.cpp:170` — `pane.new` arms the create latch
  before the creds check and doesn't clear it on the `Failure` return → spawns a
  duplicate pane despite "no credentials" → **Issue #1458**.
- **#1049** (MEDIUM, user-visible) `AnnotateAnalysisUi_Window.cpp:209` — day→CL
  re-fire unguarded; reassigning the in-flight `shared_future` blocks the UI
  thread in its destructor → **Issue #1459**.

_Internal tooling / gate fail-opens / test+doc debt (backlog, no Issue):_
- **#329** (HIGH) `test-perf-marker-inventory.sh:30` — leak gate greps the stale
  committed `MARKER_INVENTORY.md`, not regenerated content.
- **#80** (HIGH) `test-theme-syntax-colors.sh:57` — no zero-assertion guard →
  vanished suite passes green.
- **#77** (HIGH) `test-ui-views-columns-reorder.sh:69` — no zero-test guard (+ dead
  `extract()` helper still at :27).
- **#1116** (HIGH) `pre-ship.sh:292` — strict-zone detection fails open on the
  Windows `python3` stub (swallowed exit-49); review gate N/A-passes a strict-zone
  diff.
- **#789** (HIGH) `pre-ship.sh:239` (+:227) — markdown-lint / comment-audit
  hardcode `python3`, ignoring the repo's `resolve_python` resolver.
- **#919** (HIGH) `merge_watcher.bats:516,554` — `handle_pass` tests still use the
  broken `case "$2 $3"` stub selector → zero working merge-queue-safety coverage.
- **#807** (HIGH) `README.md:70,99,104` — stale `build_and_run.ps1` path (now under
  `local/`) + false "auto-bootstraps vcvars" claim (`with-msvc.ps1` never invoked).
- **#784** (HIGH, ⚠️ PARTIAL) `postmortem-owed.sh:133` — comma-joined PR trailers
  now dedupe, but **slash-joined** (`#906/#907/#908`, the cited case) still
  re-flags every SessionStart.

**Not individually re-verified this pass:** the ~25 MEDIUM + ~60 LOW doc-drift /
stale-line-pin findings across Batches 1–12 (advisory "no-fix"; the 2026-06-08
remediation log already closed a doc-drift batch). Verify on demand before
actioning — most predate many merges and may be stale like the priority list was.

## Remediation log (2026-06-08)

Autonomous fix pass over the safe, deterministic findings (gate-false-pass +
doc-drift); user-visible product correctness/data-loss bugs routed to their own
PRs or GitHub Issues per ADR-0014. Each item verified still-alive at
`origin/develop` before acting; already-fixed ones marked accordingly.

- ✅ **#918** (coverage-delta-gate false-exempt) — FIXED: dropped the `'*'*` /
  `'*/'` bare comment-continuation cases (genuine continuations are consumed by
  the caller's `in_block_comment` state machine, so a `*`-leading line reaching
  the helper is a pointer-deref statement, not a comment) and replaced the broad
  `'/*'*) return 0` with a strip-and-classify-residual so `/* note */ code();`
  no longer exempts real surface. +2 `--selftest` FALLTHROUGH fixtures.
- ✅ **#834** (coverage.sh bare `Ui` token) — ALREADY FIXED on develop
  (`--excluded_sources "Source*Core*src*Ui"`, dir-anchored). No action.
- ✅ **#909 / #855** (build.md `build_and_run.ps1`/`build_standalone.ps1` refs) —
  FIXED → `scripts/dev/local/…`.
- ✅ **#630** (imgui-draw-pattern audit grep) — FIXED → `Source/Core/src/Ui/Smatchet*Ui*.cpp`.
- ✅ **#657** (CONTEXT.md AppController line-pins :574/:595) — FIXED → symbol-only
  (drift-proof).
- ✅ **#722** (CONTEXT.md header paths) — FIXED → `Source/Core/include/Tracker/{LabelEditDiffPure,GitHubClientHelpers}.h`.
- ✅ **#755** (test-rig.md `AppControllerDepsAdapter.cpp`) — FIXED → `GridContextDepsAdapter.cpp`.
- ✅ **#853** (ADR-0016 line-pin `OfflineQueueService.cpp:788`) — FIXED → symbol-only.
- ✅ **#940** (ADR-0018 plan ref) — ALREADY RESOLVED: tier-less
  `docs/plans/multi-grid-tabs.md` resolves via the ref-integrity resolver
  (117/117). No action.
- ✅ **#670** (Jira wrong-status transition, user-visible correctness) — FIXED:
  matcher extracted to the pure, Logger-free unit `smatchet::jira::FindJiraTransitionId`
  (`JiraIssueMappingPure.{h,cpp}`) with GLOBAL two-pass priority (exact status
  id / `to.name` across all transitions BEFORE the transition-name fallback);
  `JiraIssueMutation.cpp` calls it + logs the divergence warn on a name-fallback.
  4 doctest cases incl. the exact #670 shape (name-"Done" transition leading to
  "In Review" must lose to a later transition leading to "Done").
- ⏭ **#854** (offline scalar-edit data-loss), **#611 / #761 / #732 / #767 / #892**
  (sync-I/O on UI render thread → freeze), **#671** (orphaned subprocess),
  **#948** (tickets_v2 migration key) — user-visible → GitHub Issues (ADR-0014),
  not batched here.
- ⏭ **#908** (CMake dead sol2 re-run-cleanup group) — left as-is: editing the
  sol2 patch chain is higher-risk than the harmless dead comment; deferred.

## Sweep status & remaining work (as of 2026-07-10)

- **Post-#1174 frontier re-establishment (2026-07-10): SWEEP COMPLETE #1–#1695.**
  Work-list = all **494** merged-to-develop PRs in **(#1174, #1695]** (authoritative
  GitHub merged list, cross-validated against the develop squash log; 4 PRs needed
  manual sha resolution — #1439/#1577 edited squash subjects, #1593/#1597 true merge
  commits) minus Batch 12's 17 → **477 swept this session** as Batches 13–16
  (#1695–#1175, contiguous, newest first) + the **#1593 per-constituent special**
  (all below). Aggregate: **473 reviewed + #1593 — 56 with findings, 389 clean,
  31 fully superseded, 0 errored, 0 died; 1 CRITICAL, 4 HIGH, 21 MEDIUM, 38 LOW;
  ~16.1M tokens, ~2.7h wall.** The 5 user-visible findings → GitHub Issues
  **#1699** (B13 CRITICAL, AI-input overflow), **#1706** (B14, prefs stale
  buffers), **#1711/#1712/#1713** (B16: env-scrub `_PATH`, p4vc trailing-`\`,
  comments Gen token). Dominant recurring class across all four batches: the
  **zero-test fail-open driver** (`passed=0&&failed=0`→exit-0) — 12+ new sites.
  With the #1–#1174 baseline, **every merged PR #1→#1695 is survivor-reviewed.**
  **Batch 17 (same session) extended the frontier to #1737** — 36 PRs
  (#1696–#1737, incl. #1700 itself), 4 findings (1 MEDIUM fail-open + 3 LOW),
  0 user-visible. **Batch 18 (2026-07-11) extended the frontier to #1795** —
  55 PRs (#1738–#1795), 8 findings (5 MEDIUM incl. 1 user-visible data-loss →
  Issue #1797, + 3 LOW), 45 clean, 2 superseded. **Batch 19 (2026-07-12) extended
  the frontier to #1876** — 72 PRs (#1796–#1876), 5 findings (2 MEDIUM + 3 LOW),
  65 clean, 2 superseded, 0 user-visible. ~~**The next sweep resumes from #1877**~~
  (same recipe; sha-resolved variant recipe in the Batch 13 header for gh-less
  environments).
  **2026-08-16 — frontier now #1–#2041; the next sweep resumes from #2042.**
  Batch 22 (#2033–#2041) is the first batch whose work-list was **computed** by
  `historical-review-worklist.sh` rather than asserted — its coverage line is the
  gate's own triple.
  ~~**2026-08-29 — frontier now #1–#2175 (Batches 23 + 24); the next sweep resumes
  from #2176.**~~ Corrected 2026-09-06: #2160/#2161 were open at that sweep and
  merged into the claimed frontier afterwards (Batch 25's #2177 finding).
  **2026-09-06 — frontier now #1–#2179 (Batch 25) for PRs merged as of that date;
  the next sweep resumes from #2180 AND must check #2151 / #2164** — the PRs
  still open below the frontier at sweep time — against the GitHub merged list,
  adding each as its own `--range N N` unit once merged. A frontier is only
  contiguous for PRs merged when the sweep ran, so every batch names the open
  PRs below its frontier and the next one re-checks them, never trusting
  frontier+1 alone (§ Batch 25 late-merge rule).
  **2026-11-25 — frontier now #1–#2492 (Batch 28) for PRs merged when its
  work-list was cut; the next sweep resumes from #2493 AND must add #2485,
  #2488 and #2490 (open at the cut, merged later that day) and re-check
  #2480 / #2481 (still open).** Batches 26 and 27 recorded their frontiers
  (#2299, #2367) in their own headers only.
  **2026-12-04 — frontier now #1–#2598 (Batch 29) for PRs merged when its
  work-list was cut; the next sweep resumes from #2599 AND must re-check
  #2575, #2585 and #2589 (open below the frontier at the cut).**
  **2026-12-06 — frontier now #1–#2639 (Batch 30) for PRs merged when its
  work-list was cut; the next sweep resumes from #2640 AND must re-check
  #2585, #2627, #2631 and #2635 (open below the frontier at the cut).**
  **2026-12-06 — frontier now #1–#2654 (Batch 31) for PRs merged when its
  work-list was cut; the next sweep resumes from #2655 AND must re-check
  #2585, #2627, #2631, #2635, #2642, #2643 and #2648 (open below the frontier
  at the cut).**
  **2026-12-08 — frontier now #1–#2676 (Batch 32) for PRs merged when its
  work-list was cut; the next sweep resumes from #2677 AND must re-check
  #2585, #2635, #2648, #2656, #2662, #2663, #2665 and #2667 (open below the
  frontier at the cut).**
  Build the work-list with `historical-review-worklist.sh --json`: the
  object it emits carries the computed coverage triple alongside the units, and
  passing that whole object as the sweep workflow's `args` makes the workflow
  RETURN the triple (`result.coverage`) — quote that in the batch header, never
  a transcription of the stderr line (part 3 of the merge-commit work-list
  entry, closed 2026-08-29).
  Batch 20 (2026-08-08) is **SUPERSEDED**: it screened rather than read, and its
  work-list missed 7 merge-commit PRs, so it never covered #1878–#1940. § Batch
  20-REDO re-swept that range in full (60 PRs / 64 units, 96 findings) and
  § Batch 21 took #1941–#2032 (86 PRs, 179 findings). **Build the next work-list
  from GitHub's merged list, not the `(#N)` squash-subject scrape** — the scrape
  cannot see a true merge commit, and a merge sha must be expanded to its
  constituents before extraction or the digest reads falsely `FULLY SUPERSEDED`
  (`categories/tooling/2026-08-16-historical-review-worklist-misses-merge-commit-prs.md`).
  Full problem + fix for all 275 findings from both batches:
  [`historical-review-findings-2026-08-16.jsonl`](historical-review-findings-2026-08-16.jsonl).
- **Swept:** **#1–#1174** (batches 1–11) — **the entire merged-PR history reviewed.**
  **SWEEP COMPLETE** — Batch 11 (#116–#1, 113 PRs, the final tail incl. the early
  base-`main` PRs #1–#5) added 2026-06-13;
  Batch 10 (#117–#330, 200 PRs) added 2026-06-13;
  Batch 9 (#331–#438, 100 PRs) + Batch 8 (#439–#541, 100 PRs) added 2026-06-13;
  Batch 7 (#1029–#1174, 122 PRs) added the same day. Tooling:
  `agents/scripts/core/historical-review-survivors.sh` + the `historical-code-review`
  skill (shipped PR #968); the persisted workflow shipped PR #1182.
- **Baseline #1–#1174:** **SWEEP COMPLETE** (above). Every merged PR #1→#1174 was
  historically reviewed survivor-only against origin/develop. (#117 has no merge
  commit — open/closed-unmerged, not a develop squash — and was correctly skipped;
  #18/#72/#96 were never merged.)
- **Post-#1174 (incremental — NOT a clean frontier):** **140 PRs merged into develop
  in (#1174, #1322].** **Batch 12** (below, 2026-06-16) survivor-swept **17** of them
  (a sparse subset of #1282–#1318 surfaced as "merged-since unreviewed" this session,
  **not** a contiguous range) — 2 LOW findings (both → tooling.md, PR #1321), 13 clean,
  2 superseded. The other **~123 are NOT yet survivor-swept here.** A subset was
  spot-reviewed by per-session *rolling* backlog sweeps (e.g. #1300 reviewed
  #1261/#1266/#1293; #1302 reviewed #1268/#1274; #1304 reviewed #1301), routing findings
  to `categories/*`, but those were **never laddered into this ledger** — so there is
  **no clean contiguous reviewed frontier above #1174.** To re-establish one, run the
  persisted workflow over the full `(1174, 1322]` work-list (recipe below; ~123 PRs ≈
  6–7M tokens) and append as Batch 13.
- **Resume instructions (for PRs merged after #1174):**
  1. **Build the work-list with the gate, not by hand** —
     `bash agents/scripts/core/historical-review-worklist.sh --range <lo> <hi> [--merged-list <file>]`.
     It emits `{pr, sha}` units on stdout and a computed coverage triple on stderr,
     cross-validating GitHub's merged set against the develop-log `(#N)` scrape and
     **failing loudly** when they disagree or when no authority is available. Do NOT
     go back to a bare `gh pr list` + subject scrape: the scrape cannot see a PR
     merged with a merge commit, which is how Batch 20 lost 7 PRs while reporting a
     contiguous frontier, and how Batch 13 nearly lost 4
     (`categories/tooling/2026-08-16-historical-review-worklist-misses-merge-commit-prs.md`).
     In a `gh`-less session (every remote session) pass `--merged-list <file>` built
     from `list_pull_requests(base=develop, state=closed)` filtered on a non-null
     `merged_at` — the script refuses to emit a scrape-only list rather than
     silently understating coverage. Merge shas are expanded to one unit per
     constituent automatically (blame never attributes to a merge commit, so the
     merge sha alone yields a falsely-clean `FULLY SUPERSEDED`).
  2. Run the persisted workflow, passing the batch as `args`:
     `Workflow({ name: 'historical-review-sweep', args: [<the numbers>] })`.
     Pass a JSON array — but note this harness delivers `args` to the script as a
     **string** even when you pass an array (probe: `argType:'string'`,
     `parsedIsArray:true`), so the workflow `JSON.parse`s it internally. You don't
     stringify it yourself; you just don't rely on it arriving pre-parsed.
     The script is tracked at
     [`agents/project/workflows/historical-review-sweep.js`](../../agents/project/workflows/historical-review-sweep.js)
     — project-scoped (it embeds Smatchet paths, so it can't live in the
     portable, purity-gated `agents/_shared/workflows/`). `setup-harness.sh` links
     it into the gitignored `.claude/workflows/`, so it resolves by name across
     sessions (run `bash agents/scripts/core/setup-harness.sh claude-code` once
     after a fresh clone). **No per-batch script edit** — pass a different `args`
     list each batch; an empty/unparseable list throws loudly, never a silent
     no-op. Hold concurrency to the Opus ≤6 guardrail (the runtime cap is
     min(16,cores-2)=10 on a 12-core box, above ≤6 — use a hand-rolled 6-lane pool,
     not bare `parallel()`). Or, per PR, run `historical-review-survivors.sh --pr <N>`
     and review the survivor digest manually.
  3. Append each batch's findings here (newest on top) + commit/push.
- **Cost guide:** ~100–120 PRs/batch ≈ 4.9–7.0M output tokens, ~25–55 min wall-clock
  (Opus ≤6 pool; ~36 min for the 113-PR Batch 11, ~56 min for the 200-PR Batch 10).
- **Top still-alive findings to act on first** — ⚠️ **SUPERSEDED by the
  § Verification pass (2026-06-20) at the top of this file.** 11 of the 14 items
  in the original list were fixed by later merges (incl. #86, #854, #670,
  #611/#761/#732/#892, #671, #834/#918). The genuinely-open set is now: the 3
  user-visible defects #1138/#1158/#1049 (→ Issues #1457/#1458/#1459) plus
  internal gate/tooling debt #329/#80/#77/#1116/#789/#919/#807/#784. _(Original
  list kept for history: **#86** (CI warning gate blind under MSVC), #854 (offline
  edit data-loss), #670 (wrong Jira status transition), #611/#761/#732/#892 (sync
  I/O on UI render thread → freeze), #671 (orphaned subprocess),
  #834/#918/#329/#80/#77 (blocking gates measuring wrong / false-passing).
  User-visible ones → GitHub Issues per ADR-0014 when actioned.)_

<!-- Batches appended at the top. -->

## Batch 19 — #1876–#1796 (72-PR sweep, 2026-07-12)

Coverage: **72 reviewed — 5 with findings, 65 clean, 2 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 0 HIGH, 2 MEDIUM, 3 LOW.** Incremental on top of the Batch 18 frontier: everything merged after #1795 up to develop @ `b4227fd5`. **The frontier is now #1–#1876 contiguous; the next sweep resumes from #1877.** Survivor-filtered against origin/develop. (Same sha-resolved workflow + reviewer model as Batches 13–18; 72/72 returned, 0 died; ~25 min, ~2.64M tokens.) **All 5 findings are `userVisible:false` → NO GitHub Issues; backlog only per ADR-0014.** Cleanest batch by rate yet (90% clean). Headline is the #1840 Lua-consent TOCTOU — a safety-gate hardening gap (candidate for elevation to an Issue if the local-file-swap threat model is in scope).

### MEDIUM (2)
- **#1840 (7f8f5bad) · `Source/Core/src/AppController_LuaScriptFiles.cpp:263`** — **consent TOCTOU**: `IsLuaScriptConsented` reads the script bytes to fingerprint them then discards them, and callers re-read the file separately via sol `load_file`/`script_file` (`AppController_LuaBindings.cpp:415/568/647`) — two independent disk reads, violating the consent core's documented "hash-then-load on one read" invariant (`LuaScriptConsent.h` L33-35). A file swapped between the consent read and the loader read runs **unapproved content**. Fix: return the hashed bytes from the consent check and hand those exact bytes to the Lua loader (sol load/script from the in-memory buffer) so check and execution operate on the same bytes. _(Adversary-required hardening gap → backlog per the reviewer's userVisible:false; elevate to an Issue if local-FS-race is in the threat model.)_
- **#1815 (b656738d) · `docs/plans/n4-trackeractions-interface.md:21`** — broken cross-refs: cites `docs/plans/appcontroller-fan-in-phase5-facets.md` and `…-phase6-dissolution.md`, but both live at `docs/plans/shipped/…` (recurs at :143 and :162). Bare inline code-spans, so the ref-integrity gate doesn't catch them. Fix: add the `shipped/` prefix to all three.

### LOW (3)
- **#1834 (c0fd3ac4) · `Source/Core/src/Diagnostics/EngineContextFormat.cpp:76`** — `AppendPieState` / `AppendSelectedActors` (:100-101) call nlohmann `value()` on nested keys without a type check; a mistyped nested field (`{"pie":{"active":"yes"}}`, actor `label:42`) throws `type_error.302`, contradicting the header's "every helper tolerates mistyped keys by skipping the field" claim. The `LaunchBackgroundTask` firewall contains the throw (no crash) but the entire prefill is dropped rather than the offending field. Fix: `is_boolean()`/`is_string()` guards matching the `StrField` pattern; add a nested-mistype test.
- **#1831 (fa21e318) · `Source/Core/src/AttachmentAppUpdateService.cpp:325`** — comment (:304-308) claims a revoked-but-cached cert still fails, but the code sets `fdwRevocationChecks = WTD_REVOKE_NONE`, disabling ALL revocation checking; `WTD_CACHE_ONLY_URL_RETRIEVAL` is a no-op unless revocation is enabled, so a known-revoked cert chaining to a trusted root would pass — weaker than documented. Fix: set `WTD_REVOKE_WHOLECHAIN` (keeping cache-only for offline) to match intent, or correct the comment.
- **#1868 (1778bd0e) · `docs/plans/deferred/subagent-eval-flywheel.md:5`** — status line cites `docs/plans/subagent-eval-agentic-coverage.md`; the file lives at `docs/plans/active/…` (every other ref uses the `active/` prefix). Fix: add `active/`.

**Clean (65, surviving lines reviewed, no findings):** #1876, #1875, #1873, #1872, #1871, #1869, #1867, #1865, #1864, #1863, #1862, #1861, #1860, #1859, #1858, #1857, #1855, #1853, #1852, #1851, #1849, #1848, #1847, #1846, #1845, #1844, #1843, #1842, #1841, #1839, #1838, #1837, #1836, #1835, #1833, #1832, #1830, #1829, #1828, #1827, #1826, #1825, #1824, #1823, #1822, #1821, #1819, #1818, #1817, #1816, #1814, #1813, #1812, #1811, #1810, #1809, #1807, #1806, #1805, #1804, #1803, #1801, #1800, #1799, #1798.

**Fully superseded (2, no review surface):** #1820, #1796 — every introduced line was changed/removed by a later PR; excluded by construction.

## Batch 18 — #1795–#1738 (55-PR sweep, 2026-07-11)

Coverage: **55 reviewed — 8 with findings, 45 clean, 2 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 0 HIGH, 5 MEDIUM, 3 LOW.** Incremental on top of the Batch 17 frontier: everything merged after #1737 up to develop @ `1f4b2da4` (includes the fail-open remediation campaign PRs #1768–#1776 and this session's own #1738–#1740). **The frontier is now #1–#1795 contiguous; the next sweep resumes from #1796.** Survivor-filtered against origin/develop. (Same sha-resolved workflow + reviewer model as Batches 13–17; 55/55 returned, 0 died; ~17 min, ~1.76M tokens.) **One MEDIUM (#1742) is `userVisible:true` (data-loss) → GitHub Issue #1797 (ADR-0014); the other 7 findings are internal → backlog only.** Two notable linkages: #1756 is a **live recurrence of Batch 16's #1221** (the Lua ai.prompt in-flight-slot exception-leak — the god-file split relocated the code to `AppController_LuaBindings_Ai.cpp` and #1221's fix was never applied); #1774's `test-all.sh` `CI_SKIP_RE` finding is the anchoring weakness first flagged as Batch 13's #1692, now escape-marked but still latent.

> **Remediation (2026-07-12) — the 3 product-code findings, fixed:** **#1742** (data-loss) →
> `SaveAutomationScriptContent` now routes through `ConfigManager::AtomicWriteTextFile` (temp+rename;
> the trunc-then-unchecked-write can no longer destroy `Automation.lua` on an I/O error) — closes
> **Issue #1797**. **#1756** (Lua lockout) → `LuaAiPromptGlue` releases the in-flight slot via an RAII
> guard on every exit path, not just the happy path (the relocated #1221). **#1785** (false-Ok) →
> `ClassifyRejectedHttpStatus` promoted to the shared `Tracker/TrackerError.h`; the Jira mutation
> branches + Plane project-resolve now share one 2xx-guard (new doctest in `Tracker2xxErrorGuard.test.cpp`).
> Verified: unit tests 50 cases / 165 assertions green; strict-zone lint + dup + include-cycle clean.
> The 5 remaining findings (#1789 vacuous test, #1774 / #1760 / #1752 gate fail-opens, #1795 doc) are
> follow-up PRs.

### MEDIUM (5)
- **#1742 (1461bee3) · `Source/Core/src/AppController_LuaScriptFiles.cpp:170`** — **user-visible data-loss**: `SaveAutomationScriptContent` opens with `std::ios::trunc` (destroying `Automation.lua` up front), writes `ofs << content`, then `return true` with no stream-state check or flush. An I/O error (disk full/quota/device) after open silently loses the script while the caller is told the save succeeded. Fix: `ofs.flush(); if (!ofs.good()) { outError=…; return false; }` — ideally write-temp + atomic-rename. → **Issue #1797**.
- **#1756 (cc9bbad0) · `Source/Core/src/AppController_LuaBindings_Ai.cpp:143`** — `LuaAiPromptGlue` claims the in-flight slot (`TryBeginLuaAiPromptTurn`) and releases it (`EndLuaAiPromptTurn`, :167) only on the success path; an exception from `AddAiContext`/`PromptAi`/the context loop unwinds through the sol2 boundary and skips the release, so `aiPromptInFlight_` stays true forever and every later `ai.prompt` is permanently rejected as re-entrant. **Same defect as #1221 (Batch 16), relocated by the god-file split and still unfixed.** Fix: RAII scope-exit guard around the slot.
- **#1789 (e7fdb36c) · `tests/ui/mobile_view_quick_switcher.test.cpp:160`** — `TabTap_CleanSwitchDoesNotPrompt` asserts only the negative (`!viewsShowDiscardConfirm`) and never confirms the tap actually switched the active view, so a silently-dropped/no-op tap passes vacuously (the bucket-E-vacuous-green class). Fix: capture the active-view id before the tap and `IM_CHECK` it changed afterward, alongside the no-modal check.
- **#1774 (2fbb3922) · `scripts/dev/test-all.sh:155`** — `CI_SKIP_RE` matched unanchored (`[[ $script =~ $CI_SKIP_RE ]]`), so a future suite whose basename embeds a denylist token (`test-docs`, `test-doctor`) is silently skipped in CI while the gate passes (fail-open, shape F). No live collision today; escape-marked as reviewed by #1774 but the anchoring weakness (first flagged Batch 13 #1692) remains. Fix: anchor each token to a full basename (`^(…)$`).
- **#1760 (f1ef7437) · `agents/scripts/core/comment_audit.py:121`** — `_deviation_continuation_lines` closes a wrapped-deviation block only when paren depth `<= 0`; free-form `reason=` prose with an unbalanced `(` leaves depth `> 0` forever, so `in_block` never resets and every subsequent `//`/`*` line in the file is exempted from the comment-noise gate — a fail-open that silently exempts real commented-out code. Fix: bound the span (stop at the first non-comment line, or cap continuation lines) rather than relying on paren balance.

### LOW (3)
- **#1795 (1f4b2da4) · `docs/self-improvement/categories/test.md:46`** — coverage-reconcile claim states `DrawJqlQueryEditorEmbedded` (#767) is covered by "omnibar_search_apply.test.cpp + views_field_selection.test.cpp"; the latter has no JQL reference at all (it covers the Views-editor field-selection reseed). Fix: drop `views_field_selection.test.cpp` from the JQL mapping (conclusion still holds via the single real test).
- **#1785 (9c7956b8) · `Source/Core/src/Tracker/PlaneClient.cpp:112`** — `ResolvePlaneProject`'s non-200 branch classifies via raw `TrackerErrorFromHttpStatus` without the 2xx guard this same PR added elsewhere, so a 201/204/206 maps to `Ok()` on a return-false path. Benign today (every caller re-wraps and `Ok().IsRetryable()` is false). Fix: route through the guarded `ClassifyRejectedHttpStatus` for consistency.
- **#1752 (09d9248c) · `agents/scripts/core/develop-tip-required-green.sh:114`** — the detector relies on "newest last wins" but `gh api …/check-runs --paginate` doesn't guarantee chronological row order for re-run checks; a newest-first response keys off a stale run and can miss a terminal-red or emit a stale red. Non-blocking (advisory nudge). Fix: sort rows by `started_at`/`completed_at` (or select max-per-name explicitly) instead of depending on API order.

**Clean (45, surviving lines reviewed, no findings):** #1794, #1793, #1792, #1791, #1790, #1788, #1787, #1786, #1784, #1783, #1782, #1781, #1780, #1779, #1778, #1776, #1775, #1773, #1772, #1771, #1769, #1768, #1767, #1766, #1765, #1764, #1763, #1762, #1761, #1759, #1758, #1757, #1755, #1754, #1751, #1749, #1748, #1746, #1745, #1744, #1743, #1741, #1740, #1739, #1738.

**Fully superseded (2, no review surface):** #1753, #1750 — every introduced line was changed/removed by a later PR; excluded by construction.

> **Remediation (2026-07-12) — the 4 gate/test/doc findings, fixed:** **#1774** → `test-all.sh`'s
> CI-lane denylist now matches the EXACT basename (`^name$`) instead of an unanchored substring, so a
> future `test-docs-foo.sh` isn't silently skipped by the `test-docs` token (and the pure-logic
> `test-plan-index-robustness-bats.sh`, collateral of the old prefix, now runs — verified 6/6 local +
> self-validated by this PR's `test-all --ci` lane); `fail-open-ok` marker dropped. **#1760** →
> `comment_audit.py`'s `_deviation_continuation_lines` ends the wrapped-deviation span at the first
> non-comment line, so an unbalanced `(` in reason prose no longer leaks the noise-gate exemption onto
> every later comment (new `--selftest` deviation-wrap case). **#1752** → `develop-tip-required-green.sh`
> sorts check-runs by `started_at` so the detector's "newest last" holds regardless of `--paginate`
> order. **#1795** → `test.md` drops the bogus `views_field_selection.test.cpp` co-citation from the
> `DrawJqlQueryEditorEmbedded` JQL mapping (0 JQL refs; `omnibar_search_apply.test.cpp` is the real
> cover). Remaining Batch-18 finding: **#1789** (vacuous bucket-E test) — own follow-up PR.

## Batch 17 — #1737–#1696 (36-PR sweep, 2026-07-10)

Coverage: **36 reviewed — 4 with findings, 32 clean, 0 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 0 HIGH, 1 MEDIUM, 3 LOW.** Same-day incremental on top of the Batches 13–16 frontier: everything merged after #1695 up to develop @ `2877512f` — **the frontier is now #1–#1737 contiguous; the next sweep resumes from #1738.** Survivor-filtered against origin/develop (0 superseded — the PRs are hours old, so essentially every introduced line is alive; includes the sweep's own #1700). (Same sha-resolved workflow + reviewer model as Batches 13–16; 36/36 returned, 0 died; ~13 min, ~1.3M tokens.) **All 4 findings are `userVisible:false` → NO GitHub Issues; backlog only per ADR-0014.** The MEDIUM is another fail-open gate variant — cross-filed onto the REOPENED `fail-open-meta-gate-authoring-check` in [`categories/tooling.md`](categories/tooling.md) as sub-shape (I): a mutation gate whose scored set can silently drain to zero.

### MEDIUM
- **#1698 (e87c5b78) · `scripts/dev/mutation-smoke.sh:219`** — fail-open: scoring counts only `expect=killed` guards; FILE-MISSING/SPEC-ERROR/BUILD_FAIL outcomes silently `continue` without gating. If ALL guard mutants land in those buckets (full corpus rot after a production refactor, or a systemic build break), `scored=0` and the gate exits 0 — a green run that verified zero assertion strength, contradicting the plan's "fails loud, never silently skips-as-pass" claim. Muted today by continue-on-error, but Phase 4 graduates it to blocking. Fix: under `--gate`, exit 1 when `scored==0` (and/or fold the error buckets into a non-zero exit).

### LOW (3)
- **#1732 (2877512f) · `Source/Core/src/Ui/AdfToMarkdown.cpp:505`** — `EmitAdfCodeBlock` materializes the ENTIRE accumulated output (`const std::string current = s.out.str()`) on every code block just to inspect `current.back()` — O(blocks × total-output) quadratic conversion cost. Fix: track a `lastCh` on `AdfWalkState` (or peek the streambuf) instead of copying the growing buffer.
- **#1728 (2204ce60) · `docs/plans/shipped/god-file-splits.md:24`** (was `active/` at the time of the finding; archived to `shipped/` on campaign completion) — sibling-plan cross-refs use `../<slug>.md` (also :92/:133/:152/:153), which resolves to `docs/plans/` — but all three targets lived in `docs/plans/active/`; every link is broken. Fix: same-directory `<slug>.md` targets.
- **#1722 (dc1b693b) · `docs/plans/shipped/appcontroller-fan-in-phase6-dissolution.md:5`** — cites `docs/plans/appcontroller-fan-in-phase5-facets.md`; the Phase 5 plan lives at `docs/plans/shipped/…` (INDEX.md links the shipped/ copy). Fix: add `shipped/`.

**Clean (32, surviving lines reviewed, no findings):** #1737, #1736, #1735, #1734, #1733, #1731, #1730, #1729, #1727, #1726, #1725, #1724, #1723, #1721, #1720, #1719, #1718, #1717, #1716, #1715, #1714, #1710, #1709, #1708, #1707, #1705, #1704, #1702, #1701, #1700, #1697, #1696.

## Batch 16 — #1304–#1175 + the #1593 special (117-PR sweep, 2026-07-10) — FRONTIER COMPLETE

Coverage: **116 reviewed — 14 with findings, 96 clean, 6 fully superseded, 0 errored, 0 died** — plus the **#1593 true-merge special** (below). Net: **0 CRITICAL, 1 HIGH, 9 MEDIUM, 7 LOW.** Final installment of the post-#1174 frontier re-establishment: with Batches 13–16 + Batch 12 + the #1593 special, **every merged PR #1–#1695 is now survivor-reviewed — SWEEP COMPLETE, no gaps.** Survivor-filtered against origin/develop, so every finding is current. (Same sha-resolved workflow + reviewer model as Batches 13–15; 116/116 returned, 0 died; ~44 min, ~3.87M tokens.) **Three findings are `userVisible:true` → GitHub Issues per ADR-0014: the HIGH #1233 → Issue #1711, #1222 → Issue #1712, #1217 → Issue #1713; the other 14 are internal CI/gates/docs → backlog only.** Recurring themes: the zero-test fail-open driver cluster AGAIN (#1181 ×2, #1175, plus the in-workflow #1281 0/0-envelope variant — same class as Batch 15's five), a coverage detect self-gate that fails open on git error (#1206), and two exception-safety/generation-token state bugs in product code (#1221, #1217).

**#1593 special (true merge commit `368e1841`, 9 constituent commits):** reviewed separately — blame attributes its survivors to the 9 branch commits, not the merge sha, so the survivor extractor ran per-constituent. **Clean** — 8 of 9 commits had survivors (~1,167 lines across the CPP_CODE_AUDIT remediation: overflow-checked parsing, SSRF hardening, ParseBounded, per-turn AI cancel tokens, RAII latch resets, editor truncation guards, coverage-delta SIGPIPE fix); `f92255f0` fully superseded; no findings.

### HIGH
- **#1233 (8775fc35) · `Source/Core/src/SubprocessCapturePure.cpp:170`** — **user-visible**: `IsSensitiveEnvName` substring-matches the `"_PAT"` token, which also matches every `*_PATH` name — `LD_LIBRARY_PATH`/`DYLD_LIBRARY_PATH`/`GIT_EXEC_PATH`/`PKG_CONFIG_PATH` are scrubbed from children. `P4Annotate.cpp` sets `scrubSensitiveEnv=true`, so a p4/git child on Linux/macOS can fail to load shared libs — contradicting the documented PATH-family survival guarantee. Tests cover only `PATH`/`GIT_DIR`, so the regression is uncovered. Fix: suffix-match `_PAT` (endsWith), add `CHECK_FALSE` cases for `LD_LIBRARY_PATH`/`GIT_EXEC_PATH`. → **Issue #1711**.

### MEDIUM (9)
- **#1281 (b3f31f18) · `.github/workflows/build-and-test.yml:1139`** — the childlog-extraction `sed 's/.*child stdout\/stderr[^A-Za-z]*//'` also consumes the leading `/` of the absolute POSIX temp path, leaving a relative path that never exists → the per-test ImGui failure reasons are NEVER captured on the Linux bucket-E lane (the :613 twin works only because Windows paths start with a drive letter). Fix: exclude `/` from the consumed class.
- **#1281 (b3f31f18) · `.github/workflows/build-and-test.yml:1177`** — a well-formed envelope with `passed=0 failed=0` stays `status=ok`, breaks the retry loop, and the lane passes green with zero tests executed under `--all`. Fix: treat `passed==0` as `status=broken`.
- **#1223 (facbc2ca) · `docs/agent-rules/build.md:68`** — doc-vs-code drift on a gated preset literal: claims `ninja-msvc-asan` "does not enable tests" (+ manual `-DSMATCHET_BUILD_TESTS=ON` step), but CMakePresets.json:136 bakes `SMATCHET_BUILD_TESTS: ON` into the preset. Fix: rewrite to the preset's actual default.
- **#1222 (6b6ea431) · `Source/Core/src/Ui/P4vLaunch.cpp:183`** — **user-visible**: the custom-command injection guard rejects embedded quotes in `{file}`/`{cl}` but not a TRAILING BACKSLASH — a value ending `\` escapes the template's closing wrap quote, un-terminating the argument and shifting the p4vc boundary (the exact sibling vector this PR fixed in the helper). Fix: reject/sanitize trailing `\` on the raw-template path. → **Issue #1712**.
- **#1221 (85d7e785) · `Source/Core/src/AppController_LuaBindings.cpp:602`** — `EndLuaAiPromptTurn()` (clears `aiPromptInFlight_`) is happy-path-only; an exception from `LuaTableToAiContextBlock`/`AddAiContext`/`PromptAi` unwinds past it, the flag stays set, and every later `ai.prompt` is rejected as re-entrant — permanent feature lockout after one error. Fix: RAII scope guard (or try/catch + release + rethrow).
- **#1217 (3c10e1d1) · `Source/Core/src/Ui/SmatchetCommentsModalUi.cpp:196`** — **user-visible**: `OpenCommentsModal` resets the state struct (Gen→0) then `++Gen`, so the documented monotonic stale-post-back generation token is always 1 — inert. A slow open-fetch landing after a post-triggered re-fetch of the same issue overwrites fresher results, momentarily dropping a just-posted comment. Fix: keep the counter out of the reset (static monotonic counter). → **Issue #1713**.
- **#1206 (f8e746d1) · `.github/workflows/coverage.yml:96`** — the detect self-gate computes `changed` via `git diff … || true`; any git failure yields empty `changed` → `run=false` → the REQUIRED coverage context fake-greens, contradicting the block's own "must NEVER fake-green" comment. Fix: on fetch/diff failure default `run=true`.
- **#1181 (5ba0c5af) · `scripts/dev/test-ui-annotate-before-cl-cue.sh:60`** — zero-test fail-open (the Batch-15 driver cluster again): `passed=0/failed=0` exits 0 green. Fix: `PASSED>=1` floor.
- **#1181 (5ba0c5af) · `scripts/dev/test-ui-toolbar-append-cache-cue.sh:60`** — same fail-open in the sibling driver. Fix: same floor.

### LOW (7)
- **#1261 (e6445a27) · `Source/Core/src/Ui/SmatchetOmnibarUi.cpp:120`** — comment claims the per-frame `ClassifyOmnibarInput` is "pure, allocation-free", but it constructs owning `std::string`s each call (`TrimCopyAsciiWhitespace`, `ToLowerAsciiCopy`) — per-frame copies while the omnibar is visible (bounded/SSO). Fix: fix the wording, or cache the classification on buffer change.
- **#1217 (3c10e1d1) · `Source/Core/src/AppController_CatalogAndFieldEdit.cpp:853`** — backend-agnostic `FetchIssueComments` returns "Jira backend is not initialized." for any backend (GitHub/Plane); every sibling uses the generic "Tracker backend…". Fix: use the generic string.
- **#1202 (f14e5766) · `docs/guides/testing-surface.md:175`** — § 5.1 backlog line-pins drifted (verified: :175 → debt.md:65 now an unrelated race entry; :181 → applied.md:265 now a postmortem). Fix: re-anchor to headings, not line numbers.
- **#1198 (2ae42828) · `tests/ui/reset_layout_docking.test.cpp:76`** — raw `new` inside a `unique_ptr` ctor; house rule is `make_unique`. Test-only, no leak. Fix: `std::make_unique`.
- **#1186 (14c9c58e) · `tests/Core/UserInfoActivityCancelUaf.test.cpp:197`** — the "cancel signalled before worker starts" TEST_CASE never pre-cancels (its own comment concedes it can't); its assertions pass regardless — false confidence for the named behavior. Fix: drive the guard directly or rename to what it actually exercises.
- **#1183 (67098d12) · `docs/plans/shipped/mobile-ci-smoke-gate.md:103`** — implementation log says "8-frame state machine"/single-frame gap; shipped code is 10-frame with the 2-frame honesty-fix gap. Fix: update the log line.
- **#1175 (61bdf630) · `agents/scripts/core/test-pr-status-watch-bats.sh:48`** — the wrapper's own zero-run fail-open: zero `ok`/`not ok` lines with rc 0 → "Passed: 0 Failed: 0", exit 0. Fix: explicit 0/0 guard.

**Clean (96, surviving lines reviewed, no findings):** #1304, #1302, #1301, #1300, #1299, #1295, #1294, #1293, #1292, #1288, #1280, #1279, #1278, #1277, #1276, #1275, #1274, #1273, #1272, #1271, #1270, #1269, #1268, #1266, #1265, #1264, #1263, #1260, #1259, #1258, #1257, #1256, #1255, #1253, #1252, #1251, #1250, #1248, #1247, #1246, #1245, #1244, #1243, #1242, #1241, #1240, #1239, #1238, #1237, #1235, #1234, #1232, #1231, #1230, #1229, #1228, #1227, #1226, #1225, #1220, #1219, #1218, #1216, #1215, #1214, #1213, #1212, #1211, #1210, #1209, #1208, #1207, #1205, #1204, #1203, #1201, #1200, #1199, #1197, #1196, #1195, #1194, #1193, #1192, #1191, #1190, #1189, #1188, #1187, #1185, #1184, #1182, #1180, #1179, #1178, #1177.

**Fully superseded (6, no review surface):** #1303, #1267, #1262, #1249, #1224, #1176 — every introduced line was changed/removed by a later PR; excluded by construction.

## Batch 15 — #1435–#1305 (120-PR sweep, 2026-07-10)

Coverage: **120 reviewed — 15 with findings, 90 clean, 15 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 2 HIGH, 6 MEDIUM, 9 LOW.** Third installment of the post-#1174 frontier re-establishment (contiguous #1435→#1305; frontier now **#1305–#1695** on top of the #1–#1174 baseline). Survivor-filtered against origin/develop, so every finding is current. (Same sha-resolved workflow + reviewer model as Batches 13–14; 120/120 returned, 0 died; ~31 min, ~3.55M tokens.) **All 17 findings are `userVisible:false` (internal CI/gates/hooks/docs) → NO GitHub Issues this pass; backlog only per ADR-0014.** Dominant theme, emphatically: the **zero-test fail-open UI-test-driver cluster** — BOTH HIGHs and 3 MEDIUMs are the same `passed=0&&failed=0`→exit-0 shape across five per-feature `test-ui-*.sh` drivers (#1384, #1364, #1405, #1383, #1372), the exact class Batches 10–11 flagged in older drivers — the template keeps being copied. Plus a new sub-shape: `set -e`+`pipefail` aborting a step before its own graceful-degradation branch (#1424 ×2). Cross-filed onto the OPEN P2 `fail-open-meta-gate-authoring-check` in [`categories/tooling.md`](categories/tooling.md).

### HIGH (2)
- **#1384 (d0c80161) · `scripts/dev/test-ui-attachment-thumbnail-loading-cue.sh:62`** — fail-open zero-test gate: after the `SMATCHET_BUILD_UI_TESTS=OFF` and `"?"` guards, the driver exits 0 whenever `FAILED=="0"` — including `passed=0/failed=0` when the `ThumbnailLoadingCue` filter matches nothing (registry entry dropped/renamed). The gate cannot catch regression of its own registration. Fix: fail on `PASSED=0 && FAILED=0` before the exit-0 path.
- **#1364 (addedce1) · `scripts/dev/test-ui-callstack-tooltip-hover.sh:82`** — same class: `passed=0 failed=0` passes the `"?"` check at :77, fails the `FAILED!="0"` check at :83, prints `Passed: 0 Failed: 0`, exits 0 — a green gate that ran no assertions. Fix: zero-run guard before the FAILED check.

### MEDIUM (6)
- **#1424 (0d2744d8) · `.github/workflows/build-and-test.yml:653`** — `result=$(bash scripts/dev/perf-run.sh … | tail -1)` runs under `bash -e` + the step's `set -uo pipefail`; a non-zero perf-run.sh fails the assignment and `set -e` aborts the step BEFORE the graceful `[ -f "$result" ]` handling and the explicitly-anticipated "first-run plumbing" warning at :661-663 — a tolerated first-run hiccup becomes a hard-red ARM64 job. Fix: `|| true` the assignment (or `set +e` bracket) so control reaches the intended `::warning::` path.
- **#1405 (b29620bb) · `scripts/dev/test-ui-omnibar-search-apply.sh:86`** — zero-test fail-open: only `"?"` and `FAILED!=0` are rejected; an "Omnibar" filter matching zero tests exits 0 green. Fix: zero-run floor (or assert `PASSED` == expected 3).
- **#1383 (0772f822) · `scripts/dev/test-ui-command-palette-inline-typing.sh:58`** — same class for the "CommandPalette" filter. Fix: zero-run guard before the `FAILED!=0` check.
- **#1372 (4a06fb20) · `scripts/dev/test-ui-ai-assistant-model-change.sh:69`** — same class for `--name=AssistantModelChange`. Fix: zero-run guard.
- **#1388 (9346fcf1) · `docs/harness/claude-code/hooks/guard-shared-tree.sh:96`** — the detection `gitopts` matches `-c` values with `-c[[:space:]]+[^[:space:]]+`, truncating at the first space inside a quoted value — `git -c user.name="a b" reset --hard` on the shared tree skips the :97 detection grep and the guard fails OPEN (early exit 0). The sibling `guard-head-drift.sh:99` was deliberately made quote-aware for exactly this. Fix: mirror it — `-c[[:space:]]+("[^"]*"|[^[:space:]]+)`.
- **#1348 (9c5a8608) · `agents/scripts/core/merge-watcher-stuck-nudge.sh:83`** — the default `--list` output prints a literal em-dash, contradicting the PR's own ASCII-only deviation note; on a cp1252 Windows console the inline python raises `UnicodeEncodeError`, and being the last command under `set -euo pipefail` the script exits non-zero — violating its "Exit 0 always / degrade silent" contract exactly when a PR is actually stuck. Fix: ASCII ` -- ` like the `--nudge` branch.

### LOW (9)
- **#1424 (0d2744d8) · `.github/workflows/build-and-test.yml:613`** — same errexit sub-shape as the MEDIUM: `childlog="$(… | grep -a 'child stdout/stderr' | …)"` under `set -e`+pipefail; a no-match grep aborts the step before the graceful "no spawned-child log path found" branch — a booted-fine run (rc=0) goes spuriously red. Fix: `|| true` the assignment.
- **#1420 (d0418faa) · `agents/scripts/core/test-shell-lint.sh:308`** — `check_pipefail_head` only recognizes plain/`local`/`export` assignment prefixes; `readonly`/`declare`/`typeset x=$(…|head)` under pipefail is silently not flagged — a miss of the exact class the rule guards. Fix: extend the alternation.
- **#1417 (51facafc) · `agents/scripts/core/workflow-watchdog.sh:121`** — amplification floor uses `-lt 100`, so an explicit `--amplification-pct 100` fires cascade on a healthy fleet where runs == expected. Dormant (non-default). Fix: `-le 100` or `-gt` comparison, or document.
- **#1412 (9438a896) · `docs/adr/0022-intent-gate-promotion.md:3`** — stale line-pin: cites `merge-gates.md:83` for the merge-queue deadlock class; that text is now at :102. Fix: re-pin or cite the section by name.
- **#1395 (8ffe3035) · `.github/workflows/perf-full.yml:113`** — comment cites a `security.md "Mesa archive integrity"` entry that exists nowhere in the repo (duplicated in `perf-pr-fast.yml:228`). Fix: add the entry or repoint both copies.
- **#1388 (9346fcf1) · `docs/harness/claude-code/hooks/guard-shared-tree.sh:97`** — the stash-pop detection branch lacks the `${gitopts}` segment its own :129 enumeration includes, so `git -C <path> stash pop` is never detected — fail-open for that form. Fix: insert `${gitopts}`.
- **#1381 (0abb10cb) · `docs/self-improvement/categories/security.md:69`** — stale line-pin: "blocking synchronous tracker call at `JiraIssueMutation.cpp:206`" now points at a closing brace; the calls are at ~:188/:216. Fix: re-pin or use function names.
- **#1352 (af3e6e24) · `tests/Core/LocalCacheManagerCorruption.test.cpp:5`** — header comment describes the abandoned v1 design (pre-open probe via a `QuarantineIfCorrupt` that exists nowhere; grep: 0 matches); shipped design is catch-in-ctor-body + `RebuildFreshAfterCorruption`/`QuarantinePath`. Fix: reword to the shipped mechanism.
- **#1340 (8458aa1d) · `docs/self-improvement/categories/security.md:77`** — stale line-pin: `CommandRegistry.cpp:302-307` for `IsAutomationSource`/`RequiresExplicitConfirm`; now :332/:337. Fix: re-pin.

**Clean (90, surviving lines reviewed, no findings):** #1435, #1433, #1432, #1430, #1429, #1428, #1427, #1426, #1425, #1423, #1422, #1421, #1416, #1415, #1414, #1413, #1411, #1410, #1409, #1408, #1407, #1406, #1404, #1403, #1401, #1400, #1398, #1397, #1396, #1394, #1393, #1391, #1389, #1387, #1386, #1385, #1382, #1380, #1376, #1375, #1374, #1373, #1371, #1370, #1367, #1366, #1365, #1363, #1361, #1360, #1359, #1358, #1357, #1356, #1355, #1354, #1353, #1350, #1349, #1347, #1346, #1345, #1344, #1343, #1342, #1341, #1339, #1338, #1337, #1336, #1335, #1334, #1333, #1331, #1330, #1329, #1328, #1327, #1326, #1325, #1324, #1323, #1322, #1321, #1320, #1319, #1315, #1314, #1313, #1305.

**Fully superseded (15, no review surface):** #1434, #1431, #1419, #1418, #1402, #1399, #1392, #1390, #1379, #1378, #1377, #1369, #1368, #1362, #1332 — every introduced line was changed/removed by a later PR; excluded by construction.

## Batch 14 — #1559–#1436 (120-PR sweep, 2026-07-10)

Coverage: **120 reviewed — 13 with findings, 104 clean, 3 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 0 HIGH, 5 MEDIUM, 11 LOW.** Second installment of the post-#1174 frontier re-establishment (contiguous #1559→#1436; frontier now **#1436–#1695** on top of the #1–#1174 baseline). Survivor-filtered against origin/develop, so every finding is current. (Same sha-resolved workflow + reviewer model as Batch 13; 120/120 returned, 0 died; ~47 min, ~4.36M tokens.) **One MEDIUM (#1554) is `userVisible:true` → GitHub Issue #1706 (ADR-0014); the other 15 findings are internal tooling/gates/docs → backlog only.** Dominant theme yet again: the **fail-open / no-op gate cluster** — 4 of 5 MEDIUMs are gates that can't catch (or can be talked out of) the regression they exist for (#1525 unanchored `cr-disposition` attestation, #1511 self-contradictory staleness predicate, #1505 unanchored broken-lane suppression, plus the #1523/#1522/#1520 LOW variants). Cross-filed onto the OPEN P2 `fail-open-meta-gate-authoring-check` in [`categories/tooling.md`](categories/tooling.md).

### MEDIUM (5)
- **#1554 (55eddeb7) · `Source/Core/src/Ui/SmatchetPreferencesUi.cpp:161`** — **user-visible**: window-close reset clears `assistantPrefsWorkingSeeded` (working copy correctly re-seeds from cfg on reopen) but never resets the function-static buffer seed flags nor requests `assistantPrefsForceBufferReseed`. Close-without-Save then reopen → InputText fields still show the DROPPED edit text (present in neither working copy nor cfg, no dirty `*`); re-editing flows the stale text back into the working copy. Fix: in `resetPreferencesWindowState` also set `d.assistantPrefsForceBufferReseed = true`. → **Issue #1706**.
- **#1525 (7df25fa3) · `agents/scripts/core/merge-gates.sh:542`** — the mandatory `cr-disposition:` attestation for a `cr-out-of-band` override is an unanchored, case-insensitive substring test over the whole PR body; a body that merely QUOTES the mechanism (pasted template/docs containing `cr-disposition:<reason>`) satisfies it, so the override bypasses the CR gate with no genuine recorded reason — the exact fail-open PR-3 closed. Fix: anchor per-line (`(?m)^\s*[-*]?\s*cr-disposition:\s*…`) and reject the literal `<reason>` placeholder.
- **#1511 (9c98b7ae) · `agents/scripts/project/test-plan-staleness.sh:63`** — the staleness gate is a near-no-op: `is_stale` needs `cited_prs` non-empty AND all post-ship sections still stubs, but `cited_prs` is read ONLY from § Implementation log, which the stub predicate requires to be empty — the two conditions are mutually near-exclusive, so the "shipped but never written up" drift it was built for can never fire. Fix: source cited PRs from a section that persists (or drop Impl-log from the stub set so a populated log + stub Deviations/Verification flags).
- **#1505 (a8bb69c7) · `agents/scripts/core/postmortem-owed.sh:202`** — `is_broken_lane` matches a configured broken-lane token against red check-names with an unanchored `grep -qiF`; a broad token ("Coverage") also suppresses a genuinely-red sibling ("Coverage-Integration"), laundering a real gate escape into a no-postmortem WARN. Dormant (registry starts empty) but fail-open once configured. Fix: anchored whole-name equality.
- **#1466 (ff1f18e6) · `docs/mobile/CHROMEBOOK_PORT_INVESTIGATION.md:203`** — broken path cross-ref: cites `Source/Core/include/Ui/SmatchetUiModeIds.h`; the header lives at `Source/Core/include/SmatchetUiModeIds.h` (no `Ui/`). Fix: drop the segment.

### LOW (11)
- **#1556 (572a952d) · `scripts/git-hooks/pre-push:221`** — header promises FAIL-OPEN on infra/tool uncertainty, but sections (D)#2 doc-checks and (D)#4 shell-lint treat ANY non-zero exit as a violation (fail-CLOSED) — an internal infra error wedges an unrelated push. Fix: split real-violation rc from infra rc as (D)#1 already does.
- **#1523 (281d16dc) · `scripts/dev/perf-baseline.sh:187`** — orphan-baseline gate fails open: if the (very specific) `Name() const override` regex matches nothing, `registered` is empty and the check exit-0s with a WARN; unparseable baseline JSON is likewise silently skipped. Fix: fail-closed on empty `registered` and on parse failure.
- **#1522 (81de3e07) · `agents/scripts/core/test-shell-lint.sh:330`** — NUL-byte guard uses GNU-only `grep -qaP '\x00'` with stderr swallowed; on BSD grep (macOS is a documented dev platform) the rule silently no-ops. Fix: `tr -d '\000' | cmp -s` probe, or gate on PCRE support; at minimum stop swallowing stderr.
- **#1520 (e807690c) · `agents/scripts/core/test-bats-ascii-names.sh:74`** — same class: `grep -P` failure hidden by `2>/dev/null` → zero matches → green PASS having scanned nothing. Fix: probe `-P` support up front and return 2, or check grep's exit status.
- **#1507 (f50b28be) · `scripts/dev/agent-eval-calibrate.py:301`** — `emit_markdown` re-parses formatted violation strings with `split(" / ")`, mis-parsing the committed label `"cr-dpapi-secret-loss / strong run"`; the per-row verdict prints "ok" for an over-threshold pair (BLOCK banner + exit code stay correct — misleading report only). Fix: return structured (label, dimension) violations instead of re-parsing.
- **#1506 (f5cd3234) · `agents/scripts/core/test-lint-hook-split.sh:229`** — with `nullglob`, an empty `QUEUE_REAL` array makes `cat "${QUEUE_REAL[@]}"` read stdin — potential hang on the failure path when stdin isn't redirected. Fix: guard on array non-emptiness or add `</dev/null`.
- **#1469 (d849b142) · `Source/Core/src/FieldEditPipelineService.cpp:125`** — when `backend->Mutations()` is null, `TryBuildFieldEditPayloadForNetwork` returns false with `outError` never set — callers (e.g. `TryPrepareOfflineFieldEdit`) surface an empty error string. Fix: set a "backend does not support issue mutations" error before the return.
- **#1466 (ff1f18e6) · `docs/mobile/CHROMEBOOK_PORT_INVESTIGATION.md:68`** — stale line-pin: `android:allowBackup="false"` cited at manifest line 7; the A8 touchscreen block shifted it to :19. Fix: re-pin or drop the number.
- **#1463 (f2100d44) · `.github/workflows/lock-cleanup.yml:13`** — comment cites `docs/plans/plan-lock-enforcement.md`, archived to `docs/plans/shipped/` by this very PR (line 12 already uses the shipped/ prefix for the sibling doc). Fix: add `shipped/`.
- **#1463 (f2100d44) · `agents/scripts/core/lock-table-cache.sh:31`** — same stale ref to the pre-archival plan path. Fix: add `shipped/`.
- **#1463 (f2100d44) · `docs/harness/claude-code/hooks/guard-plan-lock.sh:28`** — same stale ref. Fix: add `shipped/`.

**Clean (104, surviving lines reviewed, no findings):** #1559, #1558, #1557, #1555, #1553, #1552, #1551, #1550, #1549, #1548, #1547, #1546, #1545, #1544, #1543, #1542, #1541, #1540, #1539, #1538, #1537, #1536, #1535, #1534, #1533, #1532, #1531, #1530, #1529, #1528, #1527, #1526, #1524, #1521, #1519, #1518, #1517, #1516, #1515, #1514, #1513, #1512, #1510, #1509, #1508, #1504, #1503, #1502, #1501, #1500, #1499, #1498, #1497, #1496, #1495, #1494, #1493, #1492, #1491, #1490, #1489, #1488, #1487, #1486, #1485, #1484, #1483, #1482, #1481, #1480, #1478, #1477, #1476, #1475, #1474, #1473, #1472, #1471, #1470, #1468, #1467, #1465, #1464, #1462, #1461, #1460, #1456, #1455, #1454, #1453, #1452, #1451, #1450, #1446, #1445, #1444, #1443, #1442, #1441, #1440, #1439, #1438, #1437, #1436.

**Fully superseded (3, no review surface):** #1449, #1448, #1447 — every introduced line was changed/removed by a later PR; excluded by construction.

## Batch 13 — #1695–#1560 (120-PR sweep, 2026-07-10)

Coverage: **120 reviewed — 14 with findings, 99 clean, 7 fully superseded, 0 errored, 0 died.** Net: **1 CRITICAL, 1 HIGH, 1 MEDIUM, 11 LOW.** First installment of the post-#1174 frontier re-establishment (work-list = all 494 merged-to-develop PRs in (#1174, #1695] minus Batch 12's 17; this batch took the newest 120, contiguous #1695→#1560). Survivor-filtered against origin/develop (@ `b69e82f1`), so every finding is current — already-fixed/reverted code excluded by construction. (Reviewer model `code-review` opus/high via a sha-resolved variant of the persisted `historical-review-sweep` workflow — this remote session has no `gh` CLI, so each PR's squash commit was pre-resolved from the develop log and cross-validated against GitHub's merged-PR list, which also caught 4 PRs with edited/non-standard squash subjects the `(#N)`-suffix scrape misses: #1439/#1577/#1593/#1597. Concurrency 2 = the runtime cap min(16, cores−2) on this 4-core box, under the Opus ≤6 guardrail; 120/120 agents returned, 0 died; ~41 min, ~4.35M tokens.) **The CRITICAL (#1601) is `userVisible:true` → GitHub Issue #1699 (ADR-0014); the other 13 findings are internal tooling/docs → backlog only.** Recurring themes: the fail-open gate cluster once more (the HIGH is an unanchored CI denylist token; the MEDIUM is assertion-masking `rm -rf` tails in bats meta-tests), plus the usual stale-line-pin / moved-doc drift tail.

### CRITICAL
- **#1601 (b938ceb5) · `Source/Core/src/Ui/SmatchetAiAssistantUi.cpp:113`** — static-buffer overflow on a >8191-byte paste into the AI chat input. `InputBufferResizeCallback` records the dropped-byte count then returns 0 without resizing `Buf` OR resetting `data->BufSize`. But adding `ImGuiInputTextFlags_CallbackResize` (:1147) sets `is_resizable=true` in ImGui, which DISABLES the insert-time capacity clamp in `STB_TEXTEDIT_INSERTCHARS` (the pre-PR behavior the comment relies on) and lets ImGui grow its internal edit buffer to hold the full over-cap paste. At apply time ImGui calls the callback with `BufSize` enlarged to `needed+1`, then does `buf_size = callback_data.BufSize` (still enlarged) and `ImStrncpy(buf, apply_new_text, min(len+1, buf_size))` — copying the full paste into the fixed 8192-byte process-static `s_inputCharBuf`. The comment "ImGui then clamps the insert exactly as before" is false: that clamp only existed because the flag was absent. Memory corruption in exactly the scenario the truncation toast exists to report. Fix: in the `CallbackResize` branch also set `data->BufSize = kInputBufCap` (leave `Buf`/`BufTextLen`); verify against the vendored imgui `InputTextEx` apply-path; add an ASan bucket-E paste regression. → **Issue #1699**.

### HIGH
- **#1692 (681ad70b) · `scripts/dev/test-all.sh:99`** — fail-open CI denylist: `CI_SKIP_RE` uses unanchored substring tokens matched against the full script path (`[[ "$script" =~ $CI_SKIP_RE ]]` at :155). The token `test-plan-index` matches not only the intended `test-plan-index.sh` but also the distinct headless-safe Bucket-A suite `test-plan-index-robustness-bats.sh`, silently denylisting it in CI (`Passed: 0 Failed: 0 Skipped: 1`) — any failure in that suite is masked. Fix: anchor each token to a full basename (`test-plan-index\.sh`, or `(^|/)…\.sh` boundaries) and audit the other tokens for the same over-match.

### MEDIUM
- **#1605 (24fb4e71) · `tests/bats/lint_rules.bats:411`** — assertion-masking cleanup tails: the new `--scan-*` bats tests end with `rm -rf "$tmp"` AFTER their content assertions; bats doesn't run bodies under `set -e`, so the always-zero `rm -rf` becomes the test's exit status and masks a failing `[[ "$output" == … ]]` above it. A regression in the gate's `--root` scan path false-PASSes these meta-tests. Recurs at :322/:334/:346/:372/:423/:444/:458/:476. Fix: make the assertion the last command and use bats' auto-cleaned `$BATS_TEST_TMPDIR` (the `dup_audit.bats` house style), or move cleanup to `teardown()`.

### LOW (11)
- **#1680 (1878db71) · `agents/scripts/core/cost-ceiling-check.py:68`** — `int(row.get("input_tokens",0) or 0)` raises `ValueError` on a non-numeric token value; not caught by the surrounding `except OSError`, so one malformed row crashes the whole sum instead of degrading. Masked by the nudge wrapper's `|| true`, but `--blocking`/direct invocation tracebacks. Fix: wrap the two `int()` accumulations in `try/except (ValueError, TypeError): continue`, matching the existing skip-and-continue idiom.
- **#1674 (4ac9b7aa) · `docs/plans/shipped/appcontroller-fan-in-phase5-facets.md:5`** — status line cites the predecessor plan at `docs/plans/appcontroller-fan-in.md`; it now lives at `docs/plans/shipped/appcontroller-fan-in.md`. Fix: update the path.
- **#1654 (911d1b25) · `AGENTIC_INFRA_AUDIT.md:6`** — surviving audit-doc links still use the flat `docs/plans/<name>.md` layout from before the `active/`/`shipped/` reorg (lines 6, 7, 46, 120, 130, 131) — all 404. Fix: repoint to `active/agentic-infra-audit-campaign-2026-06.md`, `shipped/ai-control-policy.md`, `active/subagent-eval-agentic-coverage.md`, `shipped/mutation-testing-pilot.md`, `active/testing-surface-roadmap.md`.
- **#1640 (ff6c05d7) · `Source/Core/src/Tracker/TrackerHttpClient.cpp:39`** — the `TrackerErrorKind::None` branch hard-codes the diagnostic to `"HTTP 200"`, but the classifier maps any 2xx to `AuthenticatedReachable`; a 201/204 probe reports a misleading string. Fix: `out.Diagnostic = "HTTP " + std::to_string(classified.Status());` like the other branches.
- **#1623 (7f7807d5) · `.github/workflows/build-and-test.yml:1460`** — comment says "the 5-min step cap is the backstop" but the step cap two lines below is `timeout-minutes: 6` (inner bound is `timeout 300`). Fix: reword to 6-min (or align the cap to 5).
- **#1615 (f56694df) · `docs/guides/error-surface-inventory.md:19`** — attributes `RedactHttpBodyForLog` to `TrackerHttpUtils.cpp`, but this same PR moved it to `TrackerHttpPure.cpp` (:209); only `RedactUrlForLog` remains. Fix: update the attribution.
- **#1614 (03acf256) · `Source/Core/src/Ui/SmatchetIconPickerUi.cpp:27`** — comment claims "OpenPopup is not wrapped" to justify the `###` stable-ID, but this same PR added a wrapping `OpenPopup(const char*)` overload and the file's `#define ImGui SmatchetLocalizedImGui` alias routes :29 through it — the premise is false (behavior survives only because `###` hashes just the suffix). Fix: rewrite the comment to describe the actual wrapper + `###` contract.
- **#1594 (839f55a9) · `TEST_COVERAGE_GAP_MAP.md:10`** — stale line-pin: cites `tests/CMakeLists.txt:272` for the "each test TU lists the production sources it exercises" contract; at HEAD that comment is at :306. Fix: re-pin or de-pin to the filename (the quoted text is unique).
- **#1588 (41bc9cda) · `scripts/dev/osv-scan.py:171`** — the OSV scan only queries commit-pinned components (`scannable = [c for c in comps if c["commit"]]`); non-commit deps in the SBOM (lua 5.3.6 — known historical CVEs — and fontawesome) are silently excluded, so under the now-blocking `--fail-on HIGH` gate a HIGH Lua CVE never trips the check. Fix: also query OSV by version/ecosystem (or PURL) for non-commit deps, or at minimum emit a `::warning` per unscanned dep.
- **#1575 (fc8b9945) · `docs/self-improvement/postmortems.md:56`** — the "Filed as" cross-ref points at `categories/infra/2026-06-27-perf-pr-fast-not-required-cancelled-escape.md`, which does not exist anywhere in the repo (the infra dir holds only the 2026-07-05 texture-guard doc). Fix: create the referenced doc or repoint the link.
- **#1567 (aeb3bd52) · `docs/plans/active/tsan-imgui-linked-target.md:15`** — stale line-pin: cites `SmatchetUI.cpp:66` for the `UiDrawSession g_ui;` definition; at develop it is :71. Fix: re-pin or use a symbol reference.

**Clean (99, surviving lines reviewed, no findings):** #1695, #1694, #1691, #1690, #1689, #1688, #1687, #1686, #1685, #1684, #1683, #1682, #1681, #1679, #1677, #1676, #1675, #1673, #1670, #1668, #1665, #1663, #1661, #1660, #1659, #1658, #1657, #1656, #1655, #1653, #1651, #1650, #1649, #1648, #1647, #1646, #1645, #1644, #1643, #1642, #1641, #1639, #1638, #1637, #1636, #1633, #1632, #1631, #1630, #1629, #1628, #1627, #1626, #1625, #1624, #1622, #1620, #1619, #1618, #1617, #1616, #1613, #1612, #1611, #1609, #1608, #1607, #1606, #1604, #1603, #1602, #1600, #1599, #1598, #1597, #1592, #1587, #1586, #1584, #1582, #1581, #1580, #1578, #1577, #1576, #1574, #1573, #1572, #1571, #1570, #1569, #1568, #1566, #1565, #1564, #1563, #1562, #1561, #1560.

**Fully superseded (7, no review surface):** #1671, #1669, #1667, #1664, #1662, #1635, #1634 — every introduced line was changed/removed by a later PR; excluded by construction.

## Batch 12 — post-#1174 incremental (17-PR session sweep, 2026-06-16)

Coverage: **17 reviewed — 2 with findings, 13 clean, 2 fully superseded, 0 errored, 0 died.** Net: **0 CRITICAL, 0 HIGH, 0 MEDIUM, 2 LOW.** **First post-#1174 installment** — reviewed the merged PRs surfaced as "merged-since unreviewed" this session, a **sparse subset of #1282–#1318** (NOT a contiguous range — see § Sweep status; ~123 other post-#1174 PRs remain unswept-by-survivor here). Survivor-filtered against origin/develop, so every finding is current — already-fixed/reverted code excluded by construction. (Reviewer model `code-review` opus/high via the persisted `historical-review-sweep` workflow; 17/17 agents returned, 0 died, 0 errored.) **Both findings are `userVisible:false` (internal tooling/docs) → NO GitHub Issues; already filed to [`categories/tooling.md`](categories/tooling.md) in PR #1321 (merged).**

### LOW (2)
- **#1296 (eeeaabb7) · `tests/fuzz/README.md:27`** — broken smoke instruction. The "How it builds" block tells Linux users to run `ctest --preset ninja-fuzzer-linux`, but #1296 added `ninja-fuzzer-linux` only as a configure+build preset — there is **no `testPresets` entry** (CMakePresets.json has no testPresets section at all), and CMake test presets don't inherit from configure/build presets, so the command errors with `No such test preset`. CI is unaffected (`fuzz-smoke.yml` uses bare `ctest --output-on-failure` from the build dir; the smoke test IS registered via `add_test`, so the lane works). Fix: add a matching `testPresets` entry, or change README:27 to `ctest --test-dir build/ninja-fuzzer-linux --output-on-failure`. Filed: tooling.md (P3), PR #1321.
- **#1308 (a96b1cb0) · `agents/scripts/core/appcontroller_fan_in_audit.py` (`regression()`)** — fan-in ratchet is COUNT-based, not SET-based. `regression()` short-circuits to pass whenever `len(head_paths) <= len(base_paths)`, so a PR that drops one existing `#include "AppController.h"` includer and adds a different NEW one in the same change (net count flat) is **not** flagged — the new dependency slips through, defeating the gate's stated "block a new includer on sight" contract. The offender-listing loop below already computes the true set-difference `sorted(head_paths - base_paths)`; the count guard pre-empts it for count-neutral swaps. Fail-open. Fix: drop the count early-return, always evaluate the set-diff, FAIL on any new includer, add a same-cardinality selftest (`base={A}`, `head={B}`). Filed: tooling.md (P3), PR #1321. (Symbol-pinned, not line-pinned — verified live on develop: `def regression()` :181, count guard :186, set-diff :189.)

**Clean (13, surviving lines reviewed, no findings):** #1282, #1285, #1289, #1290, #1306, #1307, #1309, #1310, #1311, #1312, #1316, #1317, #1318.

**Fully superseded (2, no review surface):** #1284, #1297 — every introduced line was changed/reverted by a later PR (the config-string sanitize layer both PRs added is gone at HEAD); excluded by construction.

## Batch 11 — #116–#1 (FINAL, 113-PR sweep, 2026-06-13)

Coverage: **113 reviewed — 5 with findings, 16 clean, 92 fully superseded, 0 errored, 0 died.** Net: **1 CRITICAL, 2 HIGH, 0 MEDIUM, 4 LOW.** This is the **final** batch — the work-list ran from #116 all the way to **#1** (the repo's oldest merged PRs), including the early base-`main` PRs #1–#5; every one resolved as an ancestor of develop (main was folded into develop early), so **0 errored** and the sweep genuinely reaches the repo root. Survivor-filtered against origin/develop, so every finding is current — already-fixed code excluded by construction. (Reviewer model `code-review` opus/high, concurrency held to the Opus ≤6 guardrail via a hand-rolled 6-lane pool — run-journal validated max overlap **exactly 6**; 113/113 agents returned, 0 died, all 113 model `claude-opus-4-8`; windowed-read held — max per-agent **59,925** tokens, 0 over 100k; ~36.4 min, 4.88M tokens.) **All 7 findings are `userVisible:false` (internal CI gates / build scripts / docs / archived test-scaffolding) → NO GitHub Issues this pass; backlog only per ADR-0014 + the no-fix directive.** Dominant theme (one final time): the **fail-open gate cluster** — the CRITICAL (#86) is a NEW sub-shape (a required CI warning gate greps the *wrong toolchain's* warning format → always-empty match → always green under MSVC) and both HIGH (#80, #77) are the `passed=0&&failed=0`→exit-0 zero-run family. Cross-filed onto the OPEN P2 `fail-open-meta-gate-authoring-check` in [`categories/tooling.md`](categories/tooling.md).

### CRITICAL
- **#86 (b68bf09a) · `scripts/dev/test-build-warnings.sh:46`** — fail-open warning gate, blind to its own toolchain. The surviving warning grep matches only GCC's `warning: … [-Wunused-…]` tag form, but the default + CI preset is `ninja-iter-msvc` (MSVC), which emits unused-symbol warnings as numeric codes (`warning C4505/C4101/C4189/C4100`, no `[-Wunused-]` tag). So `OWNED_HITS` is always empty under MSVC → the gate always prints `Passed: 1  Failed: 0` and exits 0. `build-and-test.yml` builds `ninja-iter-msvc` then runs this script as a **required** bucket-A check (`SMATCHET_WARN_PRESET` is never set, so there is no GCC path to redeem the regex) — the gate is 100% blind to first-party unused-function/variable warnings on the only toolchain it runs under. The GCC regex was correct when #86 shipped under MinGW; a later commit flipped the default preset to MSVC without updating this surviving line. Fix: make the grep toolchain-aware — also match MSVC's codes, e.g. `grep -E 'warning:.*\[-Wunused-|warning C(4505|4101|4189|4100)'`, update the L43 comment, and add a negative test under the MSVC preset that confirms the gate catches a deliberately-unused symbol.

### HIGH
- **#80 (2e783d61) · `scripts/dev/test-theme-syntax-colors.sh:57`** — fail-open on a vanished suite. If `--test-case='SmatchetTheme*'` (L41) ever matches zero cases (suite renamed/removed/refactored out of the glob), doctest still prints `0 passed | 0 failed`, the L46 emptiness guard passes, `PASSED=0/FAILED=0`, and only `FAILED>0` is checked — so the script exits 0 (green) having run zero assertions. The wrapper exists to PROVE the per-theme syntax-palette round-trip; a disappeared suite must fail, not pass. Classic `passed=0&&failed=0` false-PASS. Fix: after parsing, assert at least one assertion ran — `if [ "$PASSED" -eq 0 ] && [ "$FAILED" -eq 0 ]; then echo 'ERROR: SmatchetTheme* matched zero assertions — suite missing?'; exit 1; fi` before the `FAILED>0` check.
- **#77 (c104ddd7) · `scripts/dev/test-ui-views-columns-reorder.sh:68`** — fail-open on a zero-test run. If `passed=0` and `failed=0` (e.g. `UI_TEST_FILTER 'ColumnsReorder'` matches nothing after a test rename, or registration is silently dropped), neither value is `'?'`, the L63 guard passes through, `FAILED!="0"` is false, and control reaches `exit 0` — greenlighting a build in which the target test never ran. Fix: add a zero-tests guard before the exit-0 path — `if [ "$PASSED" = "0" ] && [ "$FAILED" = "0" ]; then echo 'FAIL: ui_test.run matched/ran 0 tests' >&2; exit 1; fi`.

### LOW (4)
- **#105 (302eb654) · `scripts/dev/archived/test-norton-theme.sh.archived:17`** — revival instructions cite `docs/backlog/BACKLOG_PLANS.md` § 2 as the tracking doc, but that file no longer exists at develop (no successor by that name). A human following the revive steps for this archived bucket-E test hits a dead doc ref. Dormant (archived file is DO-NOT-EXECUTE). Fix: repoint the `Tracked:` line to the live doc tracking the Norton Commander palette-lock revival (a `docs/plans/*` entry), or drop the dead ref.
- **#105 (302eb654) · `tests/ui/archived/norton_commander_theme.test.cpp.archived:20`** — same stale cross-ref: the revival comment cites the removed `docs/backlog/BACKLOG_PLANS.md` § 2. Dormant (archived file is DO-NOT-COMPILE). Fix: repoint to the live tracking doc, or remove the ref.
- **#77 (c104ddd7) · `scripts/dev/test-ui-views-columns-reorder.sh:27`** — dead code: the `extract()` helper (L27-34) is defined but never called — the actual JSON parsing uses the inline `python -c` snippets at L50-52. It also embeds a walrus-assignment list comprehension (`[v := v.get(k) … for k in …]`) that reuses the loop body's assignment target and would be fragile/erroneous if ever invoked. Fix: delete the unused `extract()` function (L27-34).
- **#66 (5b740e92) · `CMakeLists.txt:761`** — the `FATAL_ERROR` message cites a broken doc path: `docs/design/applied/lua-recorded-cmd-list.md § Lua build mode`. That dir does not exist at HEAD; the doc actually lives at `docs/plans/shipped/lua-recorded-cmd-list.md` (which has the `§ Lua build mode` anchor). A contributor who trips this configure-time guard is sent to a dead path. Fix: update the path in the `FATAL_ERROR` string to `docs/plans/shipped/lua-recorded-cmd-list.md § Lua build mode`.

## Batch 10 — #117–#330 (200-PR sweep, 2026-06-13)

Coverage: **200 reviewed — 16 with findings, 61 clean, 122 fully superseded, 1 errored (#117, no merge commit).** Net: **0 CRITICAL, 1 HIGH, 4 MEDIUM, 15 LOW.** Survivor-filtered against origin/develop, so every finding is current — already-fixed code excluded by construction. (Reviewer model `code-review` opus/high, concurrency held to the Opus ≤6 guardrail via a hand-rolled 6-lane pool — run-journal validated max overlap **exactly 6**; 200/200 agents returned, 0 died, all 200 model `claude-opus-4-8`; windowed-read held — max per-agent **70,582** tokens, 0 over 100k; ~55.6 min, 8.95M tokens.) **All 20 findings are `userVisible:false` (internal tooling / gates / docs / test-scaffolding) → NO GitHub Issues this pass; backlog only per ADR-0014 + the no-fix directive.** Dominant theme (again): the **fail-open gate cluster** recurs one batch after #1192's 8-site point-fix — the lone HIGH (#329) is a NEW sub-shape (gate greps a stale checked-in doc, not the regenerated content) and all 4 MEDIUM are the `passed=0&&failed=0`→exit-0 / silent-skip family. Cross-filed onto the OPEN P2 `fail-open-meta-gate-authoring-check` in [`categories/tooling.md`](categories/tooling.md).

### HIGH
- **#329 (783b9946) · `scripts/dev/test-perf-marker-inventory.sh:30`** — fail-open gate. The GATING `perf_temp:*` leak check greps the **checked-in** `docs/perf/MARKER_INVENTORY.md`, not the regenerated inventory. Line 23 runs `perf-marker-inventory.sh --check`, which (`perf-marker-inventory.sh:151-166`) writes a temp file, diffs, then **discards** it — it never updates `MARKER_INVENTORY.md`. So if a dev adds a `perf_temp:*` marker in C++ source but doesn't regenerate the doc, the live tree leaks the marker while the stale committed doc still shows "(none — clean tree)" and the gate PASSES — defeating its sole purpose (blocking `perf_temp:*` from shipping), exactly the no-regen scenario it exists to catch. Fix: gate on the freshly regenerated content — grep the captured `$OUTPUT` (run in full/non-`--check` mode to a temp path and grep that), or have `--check` emit a machine-detectable leak signal and key the exit-1 off it.

### MEDIUM
- **#330 (218b733c) · `scripts/dev/test-ui-sync-stall-visible-cue.sh:62`** — false-PASS on zero-tests-run. The driver exits 0 whenever `FAILED==0`, with no guard that any test actually ran. If the `SyncStallVisibleCue` filter matches nothing (registration regression, rename, harness flag mis-wired), the engine reports `passed=0 failed=0` and the script exits 0 — falsely reporting the Pillar-2 "visible cue before block" invariant verified. Mitigated (not eliminated) by the CI stage being advisory. Fix: fail-closed on zero coverage before the `FAILED != 0` check — `if [ "$PASSED" -lt 2 ]; then echo 'FAIL: expected 2 SyncStallVisibleCue variants, ran '"$PASSED"; exit 1; fi` (Good+Bad).
- **#327 (e3c91847) · `scripts/dev/pillar2-scan.sh:88`** — `is_ui_reachable()` silently skips any UI-thread-reachable TU that is neither named `*Ui*.cpp/.h` / `SmatchetUI*` nor directly `#include`s `<imgui.h>`. A helper invoked from a `Draw*`/`Render*` function (or one that pulls imgui transitively via another header) is never scanned, so sync I/O on the UI path in such a file passes with no CRITICAL — a fail-open. The AST-vs-text trade-off is acknowledged in the header, but this naming/include miss is a genuine silent gap. Fix: also match files that `#include` a known UI header (e.g. `SmatchetUI*.h` / `*Ui*.h`) transitively, or scan callers of `Draw*`/`Render*` symbols; at minimum add a unit test asserting a non-`*Ui*`-named file that includes a UI header is scanned.
- **#214 (83644ca5) · `scripts/dev/test-ui-ai-assistant-enter-send.sh:56`** — fail-open on a zero-test run. When `ui_test.run` returns a valid envelope with `passed=0 failed=0` (filter matched nothing — renamed/typo'd filter, or the Ai tests compiled out while `SMATCHET_BUILD_UI_TESTS` stayed ON), control reaches L56-60 with `PASSED=0/FAILED=0`, prints "Passed: 0  Failed: 0" and exits 0 — a green pass that ran nothing. **Identical surviving logic in `test-ui-ai-assistant-panel-dock-swap.sh` and `test-ui-ai-prefs-autosave-flow.sh`.** Fix: before the final `exit 0`, guard the empty run — `if [ "$PASSED" = "0" ] && [ "$FAILED" = "0" ]; then echo 'FAIL: 0 tests matched filter '$FILTER >&2; exit 1; fi` (apply to all three drivers).
- **#134 (3e19f93f) · `scripts/dev/test-config-migration.sh:93`** — gate fails OPEN on zero assertions: the wrapper only checks `[ "$FAILED" -gt 0 ]`, never asserts `PASSED -gt 0`. If the `--test-case='ConfigMigration*'` filter (L77) matches zero cases (renamed/relocated), doctest prints `0 passed | 0 failed`, the script prints "Passed: 0  Failed: 0" and exits 0 — a silent false-PASS that reports green while running no tests. Fix: add a positive-progress guard after parsing — `if [ "${PASSED:-0}" -eq 0 ]; then echo 'ERROR: 0 assertions ran — ConfigMigration filter matched no cases'; exit 1; fi`.

### LOW (15)
- **#330 (218b733c) · `tests/ui/sync_stall_visible_cue.test.cpp:32`** — stale doc-drift in a surviving comment: states "The ninja-ui-test-msys2 preset enables the flag". MSYS2 was retired (AGENTS.md MSYS2-retired); `SMATCHET_DEBUG_VISIBLE_CUE_HARNESS` is enabled via the `ninja-ui-test-msvc` preset (CMakePresets.json + driver/CI). Fix: replace `ninja-ui-test-msys2` with `ninja-ui-test-msvc`.
- **#328 (sha n/a) · `scripts/dev/perf-baseline-bootstrap.py:51`** — `--runner-os` defaults to `"windows-msys2-ucrt64"`, but the only caller (`perf-pr-fast.yml`) builds via MSVC (`ninja-iter-msvc` + `msvc-dev-cmd`) and never overrides it. MSYS2/UCRT64 is retired. Every bootstrapped baseline records a `captureRunnerOs` that misnames the toolchain. Metadata-only (not used in gate comparison), so cosmetic. Fix: default to a MSVC-accurate label (e.g. `"windows-msvc"`) or have the workflow pass `--runner-os` explicitly.
- **#327 (e3c91847) · `scripts/dev/pillar2-scan.sh:14`** — header comment claims the scanner is invoked by "bash scripts/dev/test-all.sh (auto-enrolled scan over changed files)", but `test-all.sh` contains zero references to pillar2. Doc-vs-code drift in a surviving comment: overstates where the gate runs. Fix: wire `pillar2-scan.sh` into `test-all.sh` over changed files, or drop/correct the `test-all.sh` line to reflect the actual paths (pre-commit hook + Claude wrapper + manual + CI).
- **#321 (c90382b3) · `scripts/dev/perf-baseline.sh:127`** — in `capture()`'s embedded Python, L124 guards `raw.get("data")` with `isinstance(raw, dict)`, but the `elif isinstance(raw.get("rows"), list)` on L127 calls `.get` on `raw` unguarded. A top-level array/scalar JSON raises `AttributeError` with an ugly traceback instead of the clean "ERROR: no rows[] payload" on L133. Fails closed (non-zero exit, no baseline written) — purely a worse error message. Fix: guard the elif the same way (`elif isinstance(raw, dict) and isinstance(raw.get("rows"), list):`).
- **#305 (48340053) · `agents/_shared/token-tracking/skill-load-log.py:116`** — `stdin_obj.get("duration_ms")` reads a top-level field Claude Code's PostToolUse payload does not provide (it is `session_id`/`tool_name`/`tool_input`/`tool_response` only). The recorded `duration_ms` is therefore always null; the sibling `agent-token-log.py:390` already hardcodes `"duration_ms": None`. The bundled test feeds a synthetic payload injecting `duration_ms`, so it passes against a shape the runtime never emits (fail-quiet); the L20 docstring compounds it. Fix: drop the field or hardcode `None` like the sibling, and correct the docstring. No functional consumer affected.
- **#304 (1667d145) · `agents/_shared/skills/perf-instrument/SKILL.md:27`** — header-path drift: prose cites `SMATCHET_UI_PERF_SCOPE` from `Source/Core/include/UiPerfMonitor.h`, but at origin/develop it lives at `Source/Core/include/Ui/UiPerfMonitor.h` (note the `Ui/` subdir). The `#include "UiPerfMonitor.h"` directive form is correct (build include path covers `Ui/`), so only the def-site pin is wrong. Same drift mirrored in `agents/core/perf-instrument.md` (in sync, so no V7 break — both wrong). Fix: update the path in both files.
- **#258 (sha n/a) · `tests/ui/whisper_ai_assistant_autosend.test.cpp:29`** — the test replica's drift-warning comment hard-pins production source line ranges (`SmatchetAiAssistantUi.cpp:253-292` at L29, `:393-394` at L140). The absolute pins silently rot whenever the source shifts; nothing gates them. Fix: replace with a stable symbol/function-name anchor (e.g. "the `ConsumePendingReloadItemId` + `ReloadUserBufAndMoveToEnd` block in `SmatchetDrawAiAssistantPanel`").
- **#222 (sha n/a) · `tests/ui/ai_prefs_autosave_flow.test.cpp:210`** — stale line-pin in an explanatory comment: cites `SmatchetPreferencesUi.cpp:197-206` as the cancel-on-close close-handler, but at origin/develop those lines are `CopyStringToBuffer`/inherit-field-buffer code. The pin drifted as the source grew. Fix: drop the brittle line range (keep filename + behavior description) or re-pin.
- **#204 (a390c2bc) · `.github/CODEOWNERS:62`** — `/.claude/CLAUDE.md @alexandrosk0` targets a gitignored/untracked path (`.gitignore:65` `.claude/`). A gitignored file never appears in a PR diff, so this owner mapping is permanently dead — contradicting the L59-60 comment that it protects the Claude auto-load mirror. Fix: drop L62 (`.claude/` is harness-local + gitignored) or repoint at the tracked canonical source; the `/AGENTS.md` entry on L61 already covers the real rules file.
- **#203 (sha n/a) · `.github/workflows/lock-cleanup.yml:84`** — the existence check GETs `repos/.../git/refs/locks/<slug>` (plural `refs`) and the L83 comment asserts "gh api returns non-zero on 404". The current GitHub REST API documents the single-ref GET as the SINGULAR `git/ref/{ref}`; the plural form is legacy/undocumented and its 404-vs-200-array semantics aren't guaranteed. Separately, `>/dev/null 2>&1` masks auth/rate-limit/network as "absent", so a transient error silently no-ops the delete. Fix: use the documented singular endpoint for the probe (ref WITHOUT the `refs/` prefix: `git/ref/locks/${SLUG}`); keep DELETE on the plural path; distinguish 404 from other failures.
- **#146 (d857310e) · `tests/golden/README.md:53`** — the CI-status section says the bucket-C screenshot-diff step is "Advisory (continue-on-error: true) until 2026-05-30", but today is past that date and the CI job (`build-and-test.yml:386-467`) is still `continue-on-error:true`. The doc implies a flip-to-blocking that never happened. Fix: update the date/soak language to the still-advisory reality and note the actual flip criteria.
- **#146 (d857310e) · `scripts/dev/test-screenshot-diff.sh:168`** — auto-bootstrap fail-open: when a golden is missing (not `--bootstrap`), the run writes the capture as the new golden and asserts PASS instead of failing. On a fresh checkout with no committed golden, every scenario passes vacuously. Mitigated only by the CI step being advisory + the behaviour being documented-intentional. Fix: treat a missing committed golden as a hard FAIL in CI while keeping the auto-bootstrap convenience local-only (key the soft-PASS off a dev-only env flag).
- **#145 (d125b364) · `tests/Lua/CMakeLists.txt:46`** — stale precise line-pin: comment cites the production `-mcmodel=large` gate at `CMakeLists.txt:976-989` (and `:976` next line), but at origin/develop that gate lives at ~1500 and ~1824-1844. Doc-vs-code drift on a gated literal. Fix: update the pins (the `NOT SMATCHET_LLD_PROGRAM` `-mcmodel=large` gate at ~1500 / ~1831-1844), or replace the numeric pins with a symbol reference.
- **#145 (d125b364) · `tests/Lua/CMakeLists.txt:93`** — stale precise line-pin: cites the Lua 5.3 static lib (`Smatchet_Lua_Internal`) as built "per CMakeLists.txt:336-343", but at origin/develop `add_library(Smatchet_Lua_Internal …)` is at ~755. Same gated-literal drift. Fix: repoint to ~755 or reference the target name without a line number.
- **#143 (ba1302ec) · `tests/support/LuaHostFixture.h:70`** — fixture comments (L3, L63-64) claim production parity for the `os` whitelist `{time, clock, difftime, date}` (matching `AppController_LuaBindings.cpp:358-359`), but the `osSafe` table only sets `time`/`clock`/`difftime` — `os.date` is omitted. The fixture is silently MORE restrictive than the sandbox it claims to mirror. Security contract still holds (the omission only tightens). Fix: add `osSafe.set_function("date", …)` to match, or amend the parity comments to state `date` is intentionally not mirrored.

**Fully superseded (122, no review surface):** #319, #318, #317, #315, #312, #306, #303, #302, #301, #300, #299, #297, #296, #295, #294, #293, #292, #291, #290, #288, #286, #285, #283, #282, #281, #279, #278, #277, #275, #274, #273, #272, #271, #268, #267, #265, #263, #262, #261, #259, #257, #256, #253, #247, #246, #243, #242, #241, #239, #238, #237, #235, #234, #233, #232, #231, #230, #229, #224, #221, #220, #217, #213, #211, #210, #208, #206, #200, #199, #197, #196, #193, #192, #191, #190, #189, #188, #187, #185, #184, #183, #182, #181, #180, #179, #178, #177, #175, #173, #172, #171, #169, #166, #164, #161, #160, #159, #158, #157, #152, #151, #149, #147, #144, #141, #139, #138, #137, #136, #133, #132, #131, #129, #128, #126, #125, #124, #123, #122, #121, #120, #119 — every introduced line was changed/removed by a later PR; excluded by construction. (#117 errored — no merge commit, not a develop squash.)

## Batch 9 — #331–#438 (100-PR sweep, 2026-06-13)

Coverage: **100 reviewed — 7 with findings, 41 clean, 52 fully superseded.** Net: **0 CRITICAL, 1 HIGH, 0 MEDIUM, 7 LOW.** Survivor-filtered against origin/develop, so every finding is current — already-fixed code excluded by construction. (Reviewer model `code-review` opus/high, concurrency held to the Opus ≤6 guardrail — run-journal validated max overlap **exactly 6**; 100/100 agents returned, 0 died, 0 errored, all 100 model `claude-opus-4-8`; windowed-read held — max per-agent **91,423** tokens, 0 over 100k; ~20.1 min, 4.54M tokens.) **All 8 findings are `userVisible:false` (internal tooling / gates / docs / test-scaffolding) → NO GitHub Issues this pass; backlog only per ADR-0014 + the no-fix directive.** The lone HIGH (#430) is another **fail-open gate** — a non-recursive scan blind to the subdirectory sites it claims to cover — a recurrence of the Batch-8 fail-open-gate cluster (cross-filed P1 in [`categories/tooling.md`](categories/tooling.md)).

### HIGH
- **#430 (sha n/a) · `scripts/dev/test-tooltip-wrapwidth.sh:46`** — the gate scans only the **top level** of `Source/Core/src` via `os.listdir(src_dir)` (non-recursive, root `*.cpp` only), but its header contract claims "every BeginTooltip+MarkdownPreviewRender::Render block in Source/Core/src/" (full-tree). Real markdown-tooltip sites live in subdirs the scan never reaches (`Ui/SmatchetOfflineQueueUi.cpp`, `Ui/SmatchetAiAssistantUi.cpp`, `Ui/SmatchetPlanDocViewerUi.cpp`, `Ui/SmatchetFieldRender.cpp`, `Commands/Scenarios/…`). A new offending site under `Ui/` is silently skipped — `checked` never increments, the script prints "Passed: N  Failed: 0" and exits 0: a fail-open gate that cannot catch the regression it exists to prevent. Fix: walk recursively (`os.walk(src_dir)` over all `*.cpp`), keep the per-file tooltip-block parsing as-is.

### LOW (7)
- **#420 (87b78f34) · `tests/bats/merge_gates.bats:1592`** — broken doc cross-ref: comment cites `docs/evaluation/agentic-infrastructure-2026-05-23.md`, but the doc moved to `docs/reference/` (`docs/evaluation/` no longer exists). Fix: repoint to `docs/reference/agentic-infrastructure-2026-05-23.md` (lines 1630/1674 carry the same stale path outside this PR's survivor set — fix together).
- **#420 (87b78f34) · `tests/bats/merge_gates.bats:1600`** — comment-vs-code drift: the comment describes the guarded mechanism as the defensive `|| echo -1`, but `merge-gates.sh` was refactored to parameter-expansion defaults (`ci_fail="${fields[6]:--1}"`, `cr_open="${fields[12]:--1}"`); the `|| echo -1` form no longer exists. Test assertions remain correct (both verify fail-closed blocking). Fix: reword the comment to the current `${fields[N]:--1}` default form.
- **#415 (2b1119a5) · `docs/perforce/AGENT_FLOWS.md:196`** — stale line-pin: the comment pins "test-p4-dual-vcs.sh scenario 2 (line 149)" but at origin/develop line 149 is a mid-block comment; scenario 2's empty-string `SMATCHET_LOCK_BACKEND=""` contract is at line 153 (block spans 125-168). Fix: repoint to line 153, or drop the line number and reference "scenario 2" by name.
- **#403 (eb0cde08) · `docs/perforce/RUNBOOK.md:86`** — checkpoint-recovery recipe replays journals via `Get-ChildItem … | Sort-Object Name` (lexicographic), so once rotation reaches double digits the order is wrong (`journal.10.gz` sorts before `journal.2.gz`) → out-of-sequence replay during disaster recovery. Bounded (non-canonical depot, rotation rarely double-digit) but the documented recipe is subtly incorrect. Fix: sort numerically by the rotation index (`Sort-Object { [int]($_.Name -replace '\D','') }`).
- **#398 (sha n/a) · `tests/bats/merge_gates.bats:757`** — the secondary assertion `[[ … *"2/2"* || … *"1/2"* ]]` is too loose: the test exists to prove a CheckRun "build" and a StatusContext "build" are NOT deduped to one, but the OR-branch accepts `1/2` — exactly the deduped-to-one outcome it claims to reject. Primary asserts (`status -eq 1`, `1 fail`) still verify the FAILURE blocks merge, so not fully fail-open, but the count assertion can't distinguish the collision bug. Fix: drop the `|| *"1/2"*` branch, assert only `*"2/2"*`.
- **#391 (a249cf5e) · `docs/CONTEXT.md:53`** — stale forward-reference: pins the scripts at `scripts/dev/p4-task-stream*.sh`, but they landed at `agents/scripts/project/p4-task-stream*.sh` (no `scripts/dev/` copy exists); lines 55/57 of the same section already use the correct path → internally inconsistent. Fix: update line 53 to `agents/scripts/project/p4-task-stream*.sh`, or drop the now-stale forward-reference note (PRs #380/#382 merged).
- **#364 (sha n/a) · `tests/bats/merge_watcher.bats:341`** — loose disjunction: the "handle_pass on PR-already-merged → merge_failed" test asserts `merge_failed` OR `skipped`, but the stub makes `gh repo view` succeed and only `gh pr merge` fail, so only `merge_failed` can fire; the `|| skipped` weakens the guard — a regression that early-returns to `skipped` (never attempts the merge) would still pass green. Fix: drop the `|| skipped` alternative, assert only `merge_action: merge_failed`.

**Fully superseded (52, no review surface):** #438, #437, #435, #425, #423, #422, #419, #416, #414, #413, #412, #408, #406, #402, #400, #399, #396, #395, #394, #392, #389, #388, #386, #385, #383, #382, #380, #379, #378, #376, #371, #370, #369, #367, #362, #359, #358, #356, #355, #354, #353, #351, #350, #349, #346, #345, #340, #339, #338, #336, #335, #333 — every introduced line was changed/removed by a later PR; excluded by construction.

## Batch 8 — #439–#541 (100-PR sweep, 2026-06-13)

Coverage: **100 reviewed — 12 with findings, 48 clean, 40 fully superseded.** Net: **0 CRITICAL, 6 HIGH, 6 MEDIUM, 7 LOW.** Survivor-filtered against origin/develop, so every finding is current — already-fixed code excluded by construction. (Reviewer model `code-review` opus/high, concurrency held to the Opus ≤6 guardrail cap; 100/100 agents returned, 0 died, 0 errored; ~17.8 min, 4.64M tokens.) **All 19 findings are `userVisible:false` (internal tooling / gates / docs / test-scaffolding) → NO GitHub Issues this pass; backlog only per ADR-0014 + the no-fix directive.** Dominant theme: a **fail-open gate cluster** (6 HIGH) where a probe/test driver returns green on a transient error or a zero-match filter — cross-filed as P1 in [`categories/tooling.md`](categories/tooling.md).

### HIGH
- **#519 (9aaba5c7) · `.github/actions/cr-finding-gate/action.yml:69`** — the CR-installed probe fails **OPEN** on transient API errors: it collapses every non-zero `gh` exit (genuine 404 *and* auth/network/500) to `cr_installed=false`, so the required gate posts "CR not installed", exits 0, and waves a PR through with its CodeRabbit findings un-reviewed. This is exactly the pre-H12 bug `merge-gates.sh` was hardened against (its lines 194-222 separate a real 404→absent from a transient failure). Fix: set `cr_installed=false` only on a confirmed HTTP 404; treat any non-404 as installed (fail safe / closed).
- **#513 (ce58faf1) · `scripts/dev/test-ui-mcp-lua-fresh-state-race.sh:99`** — fail-open: the driver fails only when `FAILED != 0`; if the FreshState filter matches **zero** tests, `passed=0 failed=0` exits 0 green and the cross-thread `lua_State` race this guard exists to catch could re-land undetected. Fix: also fail when zero tests executed (`if [ "$PASSED" -lt 1 ]; then …; exit 1`).
- **#452 (27419f5b) · `scripts/dev/test-ui-agent-proposal-store-sqlite.sh:65`** — fail-open: no `passed=0 && failed=0` guard between the run (L60) and the final green echo, so a zero-match AgentProposalStore filter passes with zero coverage. Sibling drivers guard this. Fix: add a zero-test guard before the final echo.
- **#452 (27419f5b) · `scripts/dev/test-ui-ai-assistant-preferences.sh:65`** — same fail-open on the AiPrefsTab filter; a renamed/zero-match filter exits green. Fix: add the zero-test guard.
- **#452 (27419f5b) · `scripts/dev/test-ui-description-tooltip-markdown-render.sh:65`** — same fail-open on the DescriptionTooltip filter (defensive cover for the be2b1d9 `wrapWidth` regression); zero matches → green, regression undetected. Fix: add the zero-test guard.
- **#452 (27419f5b) · `scripts/dev/test-ui-spawn-warmup-deterministic-gate.sh:64`** — same fail-open on the SpawnWarmup filter (the infra.md P2-line-16 deterministic gate); zero matches → green. Fix: add the zero-test guard.

### MEDIUM
- **#524 (808fde79) · `.github/actions/cr-finding-gate/action.yml:167`** — the actionable-finding count is parsed only from the **first** body line (`split("\n")[0]`); a CR banner/walkthrough preamble before "Actionable comments posted: N" makes the header invisible → real findings missed, gate fails open. (`merge-gates.sh` keeps `cr_actionable=-1` on a parse-miss → fails closed — opposite direction.) Fix: scan the whole body for the header, or fail closed when the header is absent but `n_reviews > 0`.
- **#518 (a0d2b97a) · `.github/workflows/pillar2-scan.yml:57`** — `git diff … 2>/dev/null … || true` silences all errors, so a failed fetch / unresolvable base / all-zero SHAs yields zero files and exits 0 "no first-party C++ changed" **without scanning** — a Pillar-2 escape. Fix: distinguish a git error from a genuinely empty diff (capture rc, `rev-parse --verify` the base, exit 1 on error).
- **#509 (35fc99a8) · `docs/harness/claude-code/hooks/autoregister-pr.sh:28`** — the PR number is grepped as the first `pull/[0-9]+` across the **entire** payload then `head -1`, so `gh pr create --body "supersedes pull/123"` lets the body's number win → the **wrong** PR is registered with the merge-watcher → an unintended auto-merge target. Fix: parse only the created-URL (jq on `tool_response`), or take the **last** `pull/N`.
- **#502 (1b9e607e) · `docs/CONTEXT.md:35`** — stale gated literal: the Pillar-1 row says "Perf PR-fast (windows-2022) **NOT** required on develop", but that promotion already shipped — it **is** required. Fix: update the row to "Required on develop".
- **#498 (sha n/a) · `tests/bats/markdown_links.bats:49`** — the detection/exclusion bats cases re-run **handwritten Python copies** of the lint regex instead of invoking `$LINT`: the inline `LINK_RE` omits the title-suffix branch and the inline `is_active_md` hardcodes only the `docs/plans/shipped` exclusion vs the real lint's two. A real regression in the lint would still pass the test. Fix: drive every case through the real `$LINT`.
- **#471 (5701646a) · `docs/harness/claude-code/hooks/lint-catch-all.py:59`** — the body-capture loop only appends when `j > body_start`, so a single-line `} catch (...) { return false; }` yields an empty body → misclassified as an empty catch (false CRITICAL) even though it has content. Fix: seed `body_text` with the post-`{` remainder of the opening line.

### LOW (7)
- **#502 (1b9e607e) · `docs/CONTEXT.md:37`** — count drift: claims "3 MSVC variants" but branch protection lists 2. Fix: change to 2.
- **#502 (1b9e607e) · `docs/CONTEXT.md:35`** — scenario-count drift: "all 15 scenarios" but the canonical count is 14. Fix: reconcile to 14 (or "all registered scenarios").
- **#471 (5701646a) · `docs/harness/claude-code/hooks/lint-catch-all.py:48`** — the brace scan is bounded to a 100-line window; a `catch` body extending beyond it is silently skipped (fail-open). Fix: scan to EOF, or emit a diagnostic on window-exhaustion.
- **#471 (5701646a) · `docs/harness/claude-code/hooks/lint-catch-all.py:49`** — brace depth counts braces inside string literals / comments, so `LOG_ERROR("… }")` miscounts and can misclassify the catch. Fix: skip braces inside string literals and `//` comments.
- **#447 (57081811) · `tests/support/FakePlaneFixture.h:88`** — raw `new FakeTrackerClient("Plane")`; `no-raw-new` is an absolute (0-grandfathering) rule. Fix: `std::make_unique<FakeTrackerClient>("Plane")`.
- **#446 (sha n/a) · `tests/support/FakeGitHubFixture.h:84`** — raw `new FakeTrackerClient(...)`; test scaffolding, no leak, but the same `no-raw-new` style deviation. Fix: `make_unique`.
- **#445 (4407adcd) · `tests/_debug/SmatchetAgentDebug.h:358`** — `SMATCHET_AGENT_DEBUG_FSYNC=true` only increments `fsync_count`; it does **not** fsync (no-op), yet is advertised as "semantically wired" → a latent footgun for anyone relying on it for durability testing. Fix: back it with an explicit fd + real fsync, or change the comment to "no-op (count only)".

**Fully superseded (40, no review surface):** #536, #532, #529, #528, #521, #516, #515, #512, #508, #506, #504, #503, #501, #499, #496, #494, #493, #492, #491, #489, #483, #481, #480, #479, #474, #470, #469, #468, #467, #466, #465, #464, #463, #455, #453, #451, #450, #449, #448, #440 — every introduced line was changed/removed by a later PR; excluded by construction.

## Batch 7 — newer #1029–#1174 (122-PR sweep, 2026-06-13)

Coverage: **122 reviewed — 16 with findings, 99 clean, 7 fully superseded.** Net: **0 CRITICAL, 3 HIGH, 5 MEDIUM, 10 LOW.** Survivor-filtered against origin/develop, so every finding is current — already-fixed code excluded by construction. (Reviewer model `code-review` opus/high; 122/122 agents returned, 0 died, 0 errored.) **3 user-visible findings → GitHub-Issue candidates (ADR-0014): #1158, #1138, #1049** — logged here, **NOT** filed and **NOT** fixed this pass per the no-fix directive.

### HIGH
- **#1158 (928693ae) · `Source/Core/src/Commands/PaneCommands.cpp:176`** — `pane.new` arms the deferred-create latch (`d.paneAddRequest.sourceId = focusedPane().id`, :169) **before** the `BackendCredentialsPresent` check. On absent creds the handler returns `Failure` (:176) but leaves `sourceId` set with `targetBackendKey` cleared; the host's `ApplyPaneAddAndCloseRequestsCore` keys only on `!sourceId.empty()` (no credential re-check) and creates a same-backend **duplicate pane** next frame. So `pane.new {backend:"Plane"}` with no Plane creds reports "no credentials configured" yet still spawns an unwanted pane — command reports failure but mutates state. **→ Issue candidate (user-visible).** Fix: validate creds + resolve backend/view into locals first, arm `d.paneAddRequest` only on the success path; or clear the latch (`d.paneAddRequest = PaneAddRequest{};`) before the `Failure` return.
- **#1138 (49932ed8) · `Source/Core/src/AppController_CatalogAndFieldEdit.cpp:1952`** — data race on the `gridContexts_` `std::map` **container itself**. `FetchPaneGroupMembers` runs on a `std::async` worker (`SmatchetUserInfoUi::launchMembersFetch`) and, after a multi-second blocking HTTP fetch, calls `gridContexts_.find(paneId)` for the roster write-back. Concurrently the UI thread's `TickAllContexts → retireExpiredHiddenContexts_` (AppController.cpp:797-841) **erases** from the same bare `std::map` (no guarding mutex; AppController.h:999). ADR-0012's latch/graveyard keeps the retired `GridLiveContext` object alive but does **not** serialize map-node mutation — an erase rebalances/deletes tree nodes a concurrent find traverses → UB/crash. The User-Info window can outlive a retired/hidden source pane, so the wide post-HTTP window is reachable. **→ Issue candidate (user-visible crash).** Fix: guard all `gridContexts_` structural access (find here + emplace at :487 + erase at :841) with a dedicated mutex, or snapshot the `unique_ptr<GridLiveContext>*` under that mutex before the fetch and skip the post-fetch find.
- **#1116 (17db90b3) · `scripts/dev/pre-ship.sh:283`** — strict-zone detection fails **OPEN** on Windows where `python3` resolves to the App-execution-alias stub. `command -v python3` succeeds for the stub, so the WARN fallback (:289) never fires; the actual `python3 -c …` (:285) then fails (exit 49 "Python was not found"), swallowed by `2>/dev/null … || true`, leaving `review_strict_zones` empty with no warning. A sub-60-line strict-zone diff (e.g. 30-line edit to `Source/Core/src/Sync/`) is then classified non-substantive and the review gate **N/A-passes** it (:338) — exactly the high-risk code the gate exists to force a review on. Empirically confirmed: `bash scripts/dev/pre-ship.sh --selftest` exits 1 here ("review gate passed a strict-zone diff with NO ack"). Internal-tooling (gate fail-open), not user-visible. Fix: probe a real `"$PY" -c 'import json'` invocation (not file existence), or fall back to a pure-shell `project.config.json` parse; emit WARN whenever zero zones AND cpp changed; wire the selftest into CI/SessionStart.

### MEDIUM
- **#1164 (12a5444f) · `scripts/dev/worktree-prune.sh:99`** — dirty-gate checks `git diff --quiet` + `--cached --quiet` but **not untracked files**. A merged worktree holding only untracked scratch is classed clean → shown as "would-reap" in dry-run and routed to REAP on `--apply`. No data loss (non-force `git worktree remove` at :105 refuses it, rc=128 → reap reports FAILED), but the dry-run candidate list misleads and `--apply` spuriously fails; the bats dirty-skip test only covers the staged path. Fix: treat non-empty `git -C "$path" ls-files --others --exclude-standard` as dirty=1; add a bats untracked-only case.
- **#1161 (b1cf9c0f) · `docs/harness/claude-code/hooks/guard-shared-tree.sh:79`** — linked-worktree exemption extracts one command-global `-C <path>` (`grep -oE … | tail -n1`) and exempts the **whole** command if it resolves to a foreign worktree. The :69 trigger matches if ANY mutating git op appears in a compound command, so `git -C <other-wt> merge && git reset --hard origin/develop` extracts only the worktree `-C`, resolves foreign, and exempts (:84) — letting the bare `reset --hard` in the **shared** tree escape the sibling-HEAD rug-pull guard. `tail -n1` also lets the last `-C` win. Mitigated: secondary/advisory guard (`guard-head-drift.sh` is the hard net; compound form uncommon). Fix: only exempt when EVERY mutating git op carries a `-C` to a non-integration worktree — split on `;`/`&&`/`||`/`|` and evaluate each segment's git op independently.
- **#1057 (d82b2b9f) · `tests/CMakeLists.txt:808`** — surviving comment claims the glob-vs-list guard (widened to `Plugins/` here at :810-812) is "Mirrored by `agents/scripts/core/check-test-list.sh`", but the bash mirror only scans `tests/Core/*.test.cpp` (:55 + :26 glob Core-only). No `Plugins/` coverage → an unreferenced `tests/Plugins/**/*.test.cpp` passes the local check and only trips at CMake configure. Doc-vs-code drift on a gate claim. Fix: widen `check-test-list.sh` to also scan `tests/Plugins/*/*.test.cpp`, or soften the comment to "mirror covers Core/ only".
- **#1053 (ecf911df) · `agents/scripts/core/test-gate-selftests.sh:55`** — `exposers()` scans scan-dirs **non-recursively** (`for f in "$root/$d"/*` + `[ -f "$f" ]` skips dirs), so any `--selftest`-exposing script in a subdirectory is silently excluded. `scripts/dev/local/` already holds 6 scripts. Latent fail-open in the meta-gate whose stated job is "a future gate physically cannot ship a pass-only selftest" — a selftest exposer one level deeper escapes entirely (none currently expose `--selftest`, so not yet triggered). Fix: recurse via `find "$root/$d" -type f \( -name '*.sh' -o -name '*.py' -o -name '*.bash' \)` (preserve unreadable-fail-closed + no-match suppression), or assert the top-level-only scope.
- **#1049 (15ac159d) · `Source/Core/src/Ui/AnnotateAnalysisUi_Window.cpp:209`** — the day→CL resolve launch (:196-218) is gated only on date-picker confirm + valid parse, **not** on `State().beforeClResolving`. Confirming a second date while the first server-wide `p4 changes -r -m 1 -s submitted //...` scan is in flight reassigns `State().beforeClFut` (:209), dropping the last reference to the unready `std::async` shared state — whose destruction **BLOCKS the UI thread** until the in-flight p4 scan finishes (the Pillar-2 freeze this code claims to fix). The mirror `P4ClPreview.cpp:45-56` explicitly detaches the pending future into `DetachedHoverFuts` before overwrite; this re-fire path omits the safeguard. **→ Issue candidate (user-visible UI freeze).** Fix: gate the launch on `!State().beforeClResolving`, or adopt the `P4ClPreview` detach-and-reap pattern.

### LOW (10)
- **#1168 (d147a685) · `agents/scripts/project/test-lint-rules.sh:503`** — `cmake-local-gate-ci-scope` is a greedy 80-line backward-window heuristic: any `ENV{CI}`/`ENV{GITHUB_ACTIONS}` token in the window sets `ci=1` and suppresses the finding even if it belongs to an unrelated earlier `if()` block → an unrelated CI-gated stanza upstream of a genuinely-unguarded knob-keyed `FATAL_ERROR` fails open. The `*'message(FATAL_ERROR'*` match (:498) also misses `message( FATAL_ERROR` with whitespace. Accepted cheap-heuristic per the plan's Risks; if precision matters later, scope `ci=` to the enclosing `if()/endif()` block and tolerate whitespace after `message(`.
- **#1160 · `agents/scripts/core/test-oob-label-impl.sh:68`** — `_label_is_implemented` treats any non-comment line that merely **mentions** the label as "implemented" — no check it is actually READ (no `$labels`/`gh pr view --json labels`/`has_label` context). A `*-out-of-band` label on a non-comment-but-non-reading line (a step `- name:`, an `echo`) falsely PASSES, weakening the prose-promise class the gate exists to catch; the `--selftest` only exercises a genuine reading line. Fix: require the label co-occur with a label-reading construct, or add a non-reading-line selftest fixture.
- **#1154 · `Source/Core/src/TicketFieldEditor.cpp:222`** — `LoadDurationSuggestions()` runs **every frame** the suggestions popup is open, on the ImGui render path: `ConfigManager::Load()` (memory-cached, no disk I/O, but takes a mutex + returns the full `TrackerConfig` by value — many string/vector members) then copies out the `DurationSuggestions` vector — per-frame heap-churn while the dropdown shows. Latent perf, scoped to popup-open frames; an existing backlog item already tracks `ConfigManager::Load()` render-path overhead. Fix: cache the list once on popup-open (per-widget `ImGuiStorage` / static refreshed on config-invalidate).
- **#1116 (17db90b3) · `scripts/dev/pre-ship.sh:289`** (twin of the HIGH) — the WARN "strict-zone detection skipped (the line threshold still applies)" only prints when `command -v python3` fails outright; on the common Windows-stub case (command -v succeeds, invocation fails) the operator gets **no** warning, so a silently-disabled strict-zone half looks identical to a genuinely non-substantive diff in the "gate N/A" output (:338). Fix: trigger the warning on the observable condition (`review_strict_zones` empty while `review_changed_cpp` non-empty), not on the `command -v` guard.
- **#1110 (4918b5e9) · `.github/scripts/mobile-emulator-smoke.sh:3` (+8 others)** — surviving code-comments reference the plan at `docs/plans/mobile-mvp-completion.md`, but this same PR archived it to `docs/plans/shipped/mobile-mvp-completion.md`. Stale path recurs in 8 more surviving comments: `build-and-test.yml:1214`, `mobile-emulator-smoke.yml:3`, `Tracker/TrackerHttpPure.h:7`, `AndroidApp/app/build.gradle:89`, `SmatchetActivityImeTest.java:15`, `robolectric.properties:2`, `test-android-openssl-failfast-bats.sh:13`, `tests/CMakeLists.txt:876`. Free-text comments (not gated links), so no gate breaks — misdirect a reader only. Fix: repoint each to the `shipped/` location.
- **#1101 (d806f863) · `agents/scripts/core/postmortem-owed.sh:400`** — the Core-cpp de-noise gate drops a flagged PR when `! pr_touches_core_cpp`; `pr_touches_core_cpp` runs `gh pr view … 2>/dev/null | grep -qE`, so on a transient gh/API/auth failure the pipeline emits nothing, grep returns false, the negation is true, and a **genuine** Core-cpp escape carrying an allow-listed trigger is silently suppressed (false negative — the direction the file's own :375/:381 comments call worse). Latent: advisory SessionStart nudge (never blocks merge), upstream `gh pr list` would usually fail in the same outage, and the fail-silent pattern matches sibling helpers. Optional hardening: capture `files=$(gh pr view …)`, treat empty as "no Core cpp" only when `$?`==0, else keep the PR.
- **#1085 (ecdc9332) · `agents/scripts/project/test-mobile-security.sh:130`** — `check_cmake` uses `if ! grep -Pzq …` for the `FATAL_ERROR` control-flow check; grep exits 2 on error (e.g. a `-P`/PCRE-less grep build), `! 2` is false, the block is skipped, and a missing fail-fast marker is silently treated as PASS — fail-open on a non-GNU grep. Guarded in practice (the workflow runs `--selftest` first). Fix: capture `rc=$?`, treat `rc>=2` as infra error (return 2); same for `OSSL_WARN_RE`/`grep -qF`.
- **#1085 (ecdc9332) · `agents/scripts/project/test-mobile-security.sh:32`** — documented self-disable hole (:32-37): the merge-gate poller enforces absent-check presence only for **required** contexts (`$reqAbsent` over `$reqNames`, merge-gates.sh:350); an absent non-required allow-listed check passes. A PR that deletes/renames `mobile-security.yml` in its own diff makes "Android security gate" absent, so the poller no longer blocks the #1067/#1068 regressions. Acknowledged + backlogged out-of-WS1-scope, visible in diff review. Fix: poller-wide present-assertion for allow-listed meant-to-block checks (already tracked).
- **#1060 (703261fc) · `agents/scripts/core/test-markdown-links.sh:80`** — the `--selftest` re-invokes the real diff-scope scan and asserts only a non-zero overall exit: if any other changed/untracked markdown already has a dangling link the selftest passes for the wrong reason; conversely the :87 "clean untracked file must PASS" assertion false-FAILs whenever the ambient tree has a pre-existing dangling link. Not hermetic — depends on working-tree cleanliness; errs toward false-FAIL not false-PASS of the production gate (tooling robustness only). Fix: scope the re-invocation to a temp dir / synthetic fixture (drive the python scanner over fixture files, or env-gated `TARGETS` override).
- **#1037 (5eefb9c2) · `docs/plans/build-quality-velocity-hardening.md:83`** — ~~broken markdown cross-ref~~ **RESOLVED (false positive, 2026-06-16)**: the cited link `[tracker-result-migration.md](docs/plans/tracker-result-migration.md)` uses the tier-LESS move-proof form, which is canonical per PR #890 (`test-plan-ref-integrity.sh` resolves `docs/plans/<slug>.md` against any tier) — it was never dangling. `tracker-result-migration` was archived to the `shipped/` tier in the 2026-06-16 plan-archival sweep and the tier-less link still resolves. No fix needed.

**Fully superseded (7, no review surface):** #1153, #1090, #1077, #1051, #1042, #1041, #1039 — every introduced line was changed/removed by a later PR; excluded by construction.

## Batch 6 — newer #952–#1028 (64) + older #601–#542 (50) (115-PR sweep, 2026-06-08)

Coverage: **115 reviewed — 20 with findings, 82 clean, 13 fully superseded.** Net: **1 CRITICAL, 6 MEDIUM, 13 LOW.** Survivor-filtered against origin/develop, so every finding is current (already-fixed code excluded by construction — see the Remediation log above for prior-batch fixes).

### CRITICAL
- **#565 (1a9db3b0) · `Source/Core/src/Ui/AnnotateAnalysisUi_Preferences.cpp:212`** — the `colorRow` lambda in `DrawAnnotateCacheAndColors` (render path) calls `ConfigManager::SaveAnnotateAnalysis(cfg)` **synchronously on each color-edit commit** — takes the shared config RMW mutex, re-reads merged config, JSON-encodes, atomically rewrites `smatchet_config.json` on disk, all on the UI thread. The rest of the file deliberately routes this off-thread via `PersistAnnotateCfg`/`ScheduleAnnotateConfigSaveDetached`; line 212 is the survivor on the sync path. **→ Issue candidate (joins the #611/#761 sync-I/O cluster).** Fix: `PersistAnnotateCfg("edit_color")`.

### MEDIUM
- **#975 (d304eab3) · `Source/Core/src/AppController_CatalogAndFieldEdit.cpp:681`** — `EnsureProjectComponentsLoaded` inserts the `projectComponentsInFlight_` marker into the kick-time focused context but the worker re-resolves `fieldCatalog()` at completion (L697) and erases/writes into the *completion-time* focused context. A pane focus-switch mid-fetch **permanently leaks the in-flight marker** in the original pane → that project stuck "Loading components…" forever until restart (NOT self-healing, contra the debt note). Fix: capture the kick-time `GridLiveContext*` and write through it.
- **#967 (c742847d) · `docs/harness/claude-code/hooks/guard-head-drift.sh:107`** — NEW fail-open: `all_git_ops_target_safe_worktree`'s `grep -oE` trailing boundary `(\$|[;&|)[:space:]])` is *consuming*, so `git -C /safe-wt commit;git commit` (single separator, no space) — grep eats the `;`, the second bare `git commit` loses its leading boundary and isn't extracted → exemption validates only the safe op → deny skipped → **bare commit to develop slips through**. Distinct from the shapes in tooling.md:54. Fix: zero-width trailing boundary (`grep -oP` lookahead) or normalize separators to whitespace first; add a bats case.
- **#978 (d68f0f32) · `docs/plans/active/subagent-eval-agentic-coverage.md:72`** — Phase-3 schema design uses a JSON-schema `else` clause but `validate_schema.py` only resolves `if`→`then` inside `allOf` (no `else`); implemented verbatim, the single-shot branch is never evaluated → `expectedFindingCount` silently un-enforced (false-pass), contradicting the plan's own "grill-verified" guarantee. Fix: express as two `allOf` if/then branches, or extend the validator.
- **#976 (cdc7b8dd) · `docs/agent-rules/process-rules.md:172`** — the Claude Code row prescribes `autoCompactEnabled: true` + numeric `autoCompactWindow` in `~/.claude/settings.json`; these keys appear nowhere in the repo/harness docs and don't match Claude Code's known settings schema (auto-compact isn't a numeric knob) → an operator adds a no-op key (~75% confidence). Fix: verify vs the real schema; if absent, describe the built-in auto-compact as advisory (like the Codex/Cursor rows).
- **#572 (d4a31a75) · `tests/ui/annotate_prefs_persist_flow.test.cpp:240`** — host config restore not failure-safe: the test writes a seed into the REAL config file then restores via `EndConfigSnapshot` only after all asserts; `IM_CHECK` expands to `if(!res) return;`, so a failing check skips the restore → leaves the host's real config polluted (violates the file's "byte-identical" guarantee; compounds across variants). Fix: RAII scope-guard restore on every return path.
- **#548 (e9688342) · `docs/adr/0003-github-as-itrackerclient.md:9`** — #548's link-retarget points two Context links at `../plans/active/agentic-flow-implementation.md` + `agentic-triage-flow.md`, both hard-deleted by the agentic ripout 8 days prior → 404 inside an Accepted ADR. (+2 LOW same pattern in ADR-0004.) Fix: repoint to `docs/plans/shipped/github-tracker-backend.md`.

### LOW (13)
- **#968 (d01ca584) — in the historical-review tool itself:** `historical-review-survivors.sh:157` hardcodes 40-hex SHA-1 in the blame-porcelain parser → on a SHA-256 repo every file reads as FULLY SUPERSEDED (false-clean; latent); `:173` `--context N>0` range-merge vs ±N pad can overlap → context printed twice + backwards `@@` numbers (cosmetic). Fix: accept 40-or-64-hex; merge when `gap ≤ 2*ctx+1`.
- **#1017 (508277ba)** `SmatchetResult.h:142` — `Result<T,E>` not exception-safe like sibling `Optional<T>`: assignment ops set `ok_` before a throwing placement-new + the private default ctor leaves no member; a throw → `Destroy()` runs a dtor on unconstructed storage (silent UB). Narrow (current types have noexcept moves) but a foundational reusable primitive. Fix: construct-then-commit + a constructed-member guard.
- **#962 (472c2de3)** `GridPane.h:13,72` — header still states the Slice-2 model ("exactly ONE GridLiveContext is live … until Slice 3"); Slice 3 shipped (#986) making every visible pane live; sibling headers updated, this central data-structure header missed → misstates the liveness/thread-safety model. Doc-only.
- **#578 (6eab3dbc)** `SmatchetUI.cpp:459` — `ParseImGuiHotkey` re-tokenizes the config string into a heap `vector<string>` every frame on the render path (Pillar-1 per-frame alloc); negligible but trivially memoizable.
- Doc-drift / broken-ref / stale-status cluster (all LOW, doc-only): **#1010** plan "4 PRs" miscount; **#980** `merge_gates.bats:516` ordering-coverage gap (fixture has "too many files" so the arm-order invariant is never exercised); **#952** golden-image `SMATCHET_TEST_DEFAULT_IMGUI_THEME` knob documented but unread in source; **#590** DeepSeek buffer-shape comment contradicts the sizes; **#563** `p4-annotate.md:18` duplicate `- annotate` trigger from the rename; **#555** `test-doctor.sh:91` strip-dir only removes first PATH copy; **#549** `smatchet-merge-watcher.md:90` `../guides/` link + `STRUCTURE.md:68` stale "157" (now 192) purity count; **#545×3** stale `docs/plans/active/applied/` refs in coverage-gate.yml + 2 Lua test comments; **#542** `PORTABILITY.md:34,41` stale `p4-blame` (→ `p4-annotate`).

### Prior-findings re-verification (this request's "what's been fixed")
The **Remediation log (top of file)** already records the prior-batch fixes done in the 2026-06-08 pass — confirmed independently here: **#918, #834, #630, #657, #722, #755, #853, #909/#855, #940, #670 are FIXED** at origin/develop; **#854, #611, #761, #732, #767, #892, #671, #948** are deferred to GitHub Issues (user-visible), still alive. Batch 6's survivor filter excludes all of those fixed lines automatically, so no batch-6 finding re-reports a remediated one. (Note: the new **#565** CRITICAL is the same sync-I/O class as the deferred #611/#761 — fold it into that Issue.)

## Batch 5 — PRs #602–707 (100-PR workflow sweep, 2026-06-07) — FINAL BATCH

Coverage: **100 reviewed — 13 with findings, 73 clean, 14 fully superseded.** Net: **1 CRITICAL, 1 HIGH, 3 MEDIUM, 8 LOW.** Sweep stopped here per user.

### CRITICAL
- **#611 (246b5238) · `Source/Core/src/Ui/SmatchetToolbarUi.cpp:124`** — `RefreshTrackerAppendCache()` calls `ConfigManager::LoadPersistentViewsFromDisk()` (sync ifstream + JSON parse under `GetIoMutexRef()` + OS `ScopedFileLock`) from `RenderBar()` (`:142`) on the ImGui render path → Pillar-2 CRITICAL. Memoized (backend-change/startup/post-save), but those frames block + can stall under contention with a concurrent `SavePersistentViewsToDisk`. **→ Issue candidate.** Fix: source the per-tracker append from in-memory config, or hoist off-thread (`std::async` + per-frame poll) on backend-change.

### HIGH
- **#671 (2533b9ab) · `Source/Standalone/CliCommandRunner.cpp:915`** — `SpawnAndRunHandleAsync`'s invalid-JSON `catch(...)` returns `kExitHandler` **without** sending `app.quit`, breaking its own documented invariant (`:845`) that the caller relies on. Result: when the scenario result file exists but isn't valid JSON, the spawned ephemeral instance is never told to quit → **orphaned subprocess holding a TCP port**. The other two failure branches do send the best-effort quit. Fix: POST the same `app.quit` before the `return` (mirror `:887-890`).

### MEDIUM
- **#670 (333a133f) · `Source/Core/src/Tracker/JiraIssueMutation.cpp:81`** — `FindTransitionIdInArray` applies its match priority **per-transition** instead of globally (contradicting its own doc: id → status-name → transition-name). An earlier transition whose *name* matches the requested status but whose `to.name` differs is returned ahead of a later transition that actually leads to the requested status → **the issue moves to the WRONG status in the user's Jira** (WARN logged, but wrong transition still executes). **→ Issue candidate (user-visible external mutation).** Fix: two-pass — exact id/status-name match across all transitions first, transition-name fallback only if none.
- **#630 (8a824ef7) · `docs/guides/imgui-draw-pattern.md:91`** — Rule 4's audit command greps `Source/Core/src/Smatchet*Ui*.cpp` but all UI sources are under `Source/Core/src/Ui/` → matches **zero** files, silently implying "no `static` locals to extract", defeating the rule. Fix: `Source/Core/src/Ui/Smatchet*Ui*.cpp`.
- **#620 (ac7dcb58) · `docs/self-improvement/AGENT_SELF_IMPROVEMENT.md:77`** (+85,112-114) — instructs agents to run `test-backlog-counts.sh --fix` to sync a § Index count column; the script was rewritten 2026-06-03: no `--fix` flag, the count column was deliberately removed, and the gate now **FAILS** if a count column is re-added. Following the doc trips the guard (inverse of documented effect). Fix: drop `--fix` + count-sync; state counts are on-demand via `--list` and a count column must never be re-added.

### LOW (8)
- **#664 (9765cf4a)** `SmatchetAiAssistantUi.cpp:232` — hash-collision recovery branch uses `emplace` (no-op on existing key) → returns stale plan + duplicate insertion-order key + byte-gauge drift. Unreachable (64-bit FNV collision) but the guard is a no-op. Use `[]=` / erase-then-insert.
- **#663 (57769145)** `test-ui-jira-deterministic-backend.sh:75` — `passed=0 failed=0` (filter matches nothing / all skipped) exits 0 → silent false-pass bucket-E gate. Add a positive-test floor.
- **#657 (bf921a6b)** `docs/CONTEXT.md:77` stale line refs `AppController.cpp:574/:595` (now 826/880). Use symbol-only refs.
- **#653 (9ae9c24e)** `tests/agent-eval/code-review/cr-dpapi-secret-loss.json:37` — fixture shows 3 unguarded data-loss sites but `expectedFindingCount=1`; a more-thorough prompt scoring 3 would regress to 0.0 (false gate fail). Trim to 1 site or set count=3.
- **#643 (feb9d903)** `TrackerFieldCatalogPure.cpp:195` dead `is_number_unsigned()` branch (unreachable after `is_number_integer()`); latent narrowing via `get<long long>()`. Reorder or drop.
- **#640 (bdd2644a)** `subagent-eval-flywheel.md:9` + **#623 (0772d4be)** `bug-report-font-redaction-censor.md:5,9,96` + earlier batch's #747 — same broken AGENTS.md `§ Plan *` cross-links (restructured to `§ Process rules § Plan-doc family`) + a stale in-flight-branch claim + a `log-a-bug-github.md` link now under `shipped/`.
- **#610 (f938ac5b)** `verify-cr-reply.sh:20` stale usage-example path `scripts/dev/verify-cr-reply.sh` (moved to `agents/scripts/core/`).

**Cluster (confirms batches 3–4):** Pillar-2 **sync-I/O-on-render survived decompositions** — now #611 (CRITICAL) joins #761/#732/#767/#892. Strong candidate for a single targeted audit + the accepted off-thread/`MarkPrefsDirty`/snapshot-on-open patterns. Plus the **bucket-E/gate false-pass-on-0-tests** recurrence (#663 + batch-4 #719). #670 is the one genuinely user-facing *correctness* bug (wrong Jira status).

## Batch 4 — PRs #708–808 (100-PR workflow sweep, 2026-06-07)

Coverage: **100 reviewed — 14 with findings, 75 clean, 11 fully superseded.** Net: **1 CRITICAL, 4 HIGH, 5 MEDIUM, 12 LOW.**

### CRITICAL
- **#761 (8b5a39f1) · `Source/Core/src/Ui/AnnotateAnalysisUi_Window.cpp:191`** — `DrawCallstackProcessControls` (on the render path) synchronously runs `p4 changes -r -m 1 -s submitted //...@start,end` via the blocking `P4RunCommand` subprocess on the UI thread, no cue, when the "or day" date picker is confirmed. Server-wide depot range round-trip can exceed 100 ms → freeze (Pillar-2; checklist explicitly names p4 as must-be-off-thread). Lone on-thread blocking call in a file that offloads everything else; relocated verbatim by #761's decomposition, still alive. **→ Issue candidate.** Fix: `LaunchBackgroundTask` + `PostToMainThread`, "Resolving CL…" status.

### HIGH
- **#732 (02eb69c8) · `SmatchetPreferencesUi_Templates.cpp:78`** (+90,102,127,167,179,191,216) — duration-suggestion & work-log-template sub-tabs call `SaveDurationSuggestions`/`SaveCommentTemplates` → `ConfigManager::Save` (full read-modify-write + DPAPI encrypt + disk write under 2 mutexes) **synchronously on every reorder/delete/add click** on the render thread. Sibling sub-tabs already use deferred `MarkPrefsDirty(d)`; these two are the survivors on the sync path. Fix: mutate `d.cfg.*` + `MarkPrefsDirty(d)` (or `ConfigSaveWorker`).
- **#784 (0c62b21c) · `agents/scripts/core/postmortem-owed.sh:54`** — `has_entry()` dedup regex requires the `PR ` prefix, so it matches only the FIRST PR in a multi-PR ledger entry (`## … PR #N, #M …`); comma-joined trailers (`#906/#907/#908`, `#774/#776/#778` …) are re-flagged "postmortem owed" every SessionStart despite an existing entry. **This is the source of the recurring postmortem-owed nudges.** Fix: match a bare `#N` token regardless of `PR ` prefix.
- **#789 (6987b7d5) · `scripts/dev/pre-ship.sh:126`** — markdown-lint step hardcodes `python3` (bypasses the repo's `resolve_python()`), so on Windows local the store-stub `python3` (exit 49) makes `pre-ship` print "FAIL — fix the markdown findings" even when docs are clean. Defeats the local half of the gate. Fix: resolve a working interpreter (`python3`/`python`/`py`) and fail loudly only if none runs.
- **#807 (fe06fa23) · `README.md:62,91,96`** — onboarding "one-command build" `scripts/dev/build_and_run.ps1` was relocated to `scripts/dev/local/` (file not found at origin/develop) AND the README claims it auto-bootstraps vcvars ("no Developer Prompt needed") but the chain never invokes `with-msvc.ps1`/vcvars → `cl.exe not found` from a plain shell. Fix: correct the path + the bootstrap claim (or wire the bootstrap). (2 MEDIUM, grouped.)

### MEDIUM
- **#767 (802402c3) · `SmatchetViewsDashboardUi_widgets.cpp:276`** — `ListCachedProjects()` (ifstream + JSON parse + v3 migrate + sort under global mutex) called **every frame** the project-pill popup is open. Sub-frame today (16-entry cap) + matches the accepted sibling convention (`SmatchetProjectPicker`, `SmatchetPreferencesUi` — see #892), so MEDIUM. Fix: snapshot on popup-open into `UiDrawSession`.
- **#746 (4d166612) · `scripts/dev/pre-ship.sh:93`** — comment claims "(staged, unstaged, committed)" but the bare `git diff` captures unstaged only; a staged-never-committed-no-further-edit file is clang-format/lint-skipped (silent false-pass). Fix: `git diff HEAD` or add a `--cached` pass.
- **#719 (78e19958) · `scripts/dev/test-ui-funcsize-window-render-smoke.sh:69`** — a run with `passed=0 failed=0` (filter matches nothing after a rename) exits 0 green; only `FAILED!=0` is checked. Zero-coverage green on a no-visual-validation gate. Fix: require positive count.

### LOW (12)
- **#788 (19779297)** `test-backlog-counts.sh:53` redundant `|| echo 0` double-emits for empty categories; `:61` regression-guard regex omits `debt`; `AGENT_SELF_IMPROVEMENT.md:149` § Index table omits the `debt` row.
- **#789** `md_lint.py:38` MD028 no fence tracking (latent false-positive on a fenced blockquote example); `:27` `git ls-files` returncode unchecked → silent clean from a non-repo dir.
- **#759 (0268a29b)** `with-msvc.ps1:85` when the pinned toolset isn't installed, falls back to first install but still forces `-vcvars_ver=<pin>` → vcvars fails silently, build runs in non-MSVC env (opaque `cl.exe not found`); contradicts the "exit 2" contract. (Related to the toolset-pin friction in this very session.)
- **#755 (1d88d25c)** `test-rig.md:55` names `AppControllerDepsAdapter.cpp` (renamed to `GridContextDepsAdapter.cpp` by #945).
- **#747 (ec0d1770)** `agent-kit-productization.md:5` cross-links 5 AGENTS.md subsections that no longer exist (restructured to nav-only).
- **#722 (6990b8bf)** `docs/CONTEXT.md:13,14` broken header paths — missing `Tracker/` subdir (`LabelEditDiffPure.h`, `GitHubClientHelpers.h`).
- **#709 (777dc48d)** `SubprocessCapture.cpp:475` iterator-pair `std::string(char*, const char*)` is a hard compile error on the non-glibc/BSD fallback path (unreachable on Win/Linux glibc matrix, but malformed C++); `:540` POSIX pump FD_SETs an EOF'd fd forever → 100% CPU spin if a child closes one pipe but keeps running (test-only POSIX path).

**Cluster:** Pillar-2 **sync-I/O-on-render-thread survived decompositions** — #761 (p4, CRITICAL), #732 (config save, HIGH), #767 + batch-3 #892 (cache read, MEDIUM). Worth a targeted audit + the accepted `MarkPrefsDirty`/`LaunchBackgroundTask`/snapshot-on-open patterns. Also a **gate-fails-open / false-pass** recurrence (#719/#746/#789/#788) consistent with batch 3's #834/#918.

## Batch 3 — PRs #809–925 (100-PR workflow sweep, 2026-06-07)

Ran via the `historical-review-sweep` workflow (100 code-review agents, concurrency-capped, structured output). Coverage: **100 reviewed — 20 with findings, 65 clean, 15 fully superseded.** Net: **5 HIGH, 4 MEDIUM, 14 LOW.**

### HIGH
- **#854 (7d7b2f01) · `Source/Core/src/Sync/OfflineQueueService.cpp:617`** — scalar conflict-resolve writes the chosen DISPLAY string verbatim into the payload key, but every ID/object/array-valued field (single/multi-select, status, priority, issuetype, user, component, cascading, labels) stores an object/array payload (`{"id":"3"}` …). Resolve clobbers `{"priority":{"id":"3"}}` → `{"priority":"Low"}`; `ReplayOneFieldEdit` PUTs it → Jira 400 → retries → dead-letter → **user's resolved offline edit silently lost** (despite "edit re-queued" toast). "Use Mine" equally broken. Test uses a bare-string payload so CI never sees it. **→ Issue candidate (data-loss).** Fix: route scalar "Use Mine" through the unchanged-payload path; for "Use Theirs"/"Save" rebuild via `BuildFieldPayload/BuildValue`; only overwrite with a bare string when the existing value is itself a string. Add an object-payload test.
- **#892 (1e085193) · `Source/Core/src/Ui/SmatchetPreferencesUi.cpp:324`** — `DrawTrackerRecentProjects` calls `FieldCatalogCache::ListCachedProjects()` **every frame** the Prefs→Tracker tab is open → synchronous `ifstream` read + full JSON parse + schema migration + sort on the UI render thread (Pillar-2 violation). Slow/locked/large cache file stalls the window. (Relocated by the refactor, but line 324 is the surviving call.) **→ Issue candidate (UI freeze).** Fix: read+filter once on tab-open, cache in `UiDrawSession`, refetch only on backend change / Forget; or load on a worker.
- **#834 (2fd9ef33) · `scripts/dev/coverage.sh:168`** — OCC exclude patterns use the bare token `Ui` as an unanchored case-insensitive substring → excludes far more than `Ui/`: the whole strict-zone `Source/Core/src/Commands/Builtin/` (`Builtin`), `CommandPaletteUi.cpp`, `Commands/Scenarios/UiTestScenario.cpp`, `AiContextBuilder.cpp` (`Builder`). The **blocking** coverage gate's 67% baseline is computed on a too-small surface; strict-zone code uncounted; tests there can't move the gate. Fix: anchor to a dir boundary (`Source*Core*src\Ui\`), re-verify the captured file list, re-baseline.
- **#918 (c2287c02) · `scripts/dev/coverage-delta-gate.sh:79`** — classifier `'*'*) return 0` (meant for block-comment continuations, already handled by the state machine) instead only fires on real statements starting with deref/indirection: `*out = compute();`, `*it = next();` → classified no-runtime-surface → a diff of output-pointer writes is falsely auto-EXEMPTED from the required test-delta gate (false PASS, unsafe direction; violates the file's own CONSERVATIVE contract). Fix: drop the redundant comment-continuation cases or tighten `'*'*` to a true continuation shape.
- **#919 (1d83a108) · `tests/bats/merge_watcher.bats:354`** — the two new `handle_pass` tests (enqueue-on-queue, merge-when-no-queue — the entire point of #919) FAIL on Windows: (1) the gh stub selector `case "$2 $3"` no longer matches now that #919 moved the discriminator to `$1/$2` (`gh pr merge`/`gh repo view`), falls through to `exit 0`; (2) the `PATH=$STUB_BIN gh` trick is documented non-functional on Windows (native `shutil.which` skips extensionless stubs → real `gh.exe` runs). So merge-queue-safety logic has **zero working coverage**; CI misses it (no bats on the Windows runner). Fix: drive the 3 tests through the `mw.squash_merge_pr`/`_gh_owner_repo` monkeypatch seams; if keeping a stub, name it `gh.cmd` and use `case "$1 $2"`.

### MEDIUM
- **#918 · `coverage-delta-gate.sh:77`** — `'/*'*) return 0` exempts open-and-close comment lines with trailing code (`/* note */ launchTask();`); mirror hole at `:185` (`*/` + code → `continue` drops the statement). Both silently exempt real surface. Fix: strip the comment span, classify the residual code.
- **#814 (c0e4f4e5) · `agents/scripts/project/migrate-bugs-to-issues.sh:12`** — usage header claims `--apply` "create Issues + move debt + prune bug.md" but apply only creates Issues (debt/bug.md reconciliation is manual by design). Fix: correct the header.
- **#813 (f3652350) · `project.config.json:146`** — `governance.loop_mode` is a dead knob: `_doc` (+ AI_POLICY.md, ship-loops.md) claims it's the SessionStart default, but the only consumer `clear-session-context.sh` reads only `SMATCHET_LOOP_MODE` env and hardcodes `in` else. Harmless only because both equal `in`. Fix: read `governance.loop_mode` as the unset-env fallback, or reword the docs to "advisory/unconsumed".
- **#810 (1ec969d5) · `docs/agent-rules/issue-triage.md:68`** — documents the `[issue-propose]` line as `(P<k>, area:X)` but `issue-sweep.sh:111` emits priority only `(P0)`/`(P1)`, no area. Fix: drop `area:X` from the doc or append the area label in the emitter.

### LOW (14)
- **#917** `test-lua-mirror-smoke.sh:58` `mapfile` breaks on macOS bash 3.2 (no summary line → silent gate degrade); not on CI/Win targets.
- **#915** `check-test-list.sh:29` + `tests/CMakeLists.txt:608` — substring (not path-boundary) match → a basename that's a suffix of a referenced file is falsely "referenced" → uncompiled test (the exact false-green this guard prevents).
- **#914** `infra.md:31` `test-delta-test-light-exemption` still `open` but shipped (#918) → mark applied/archive; leave sibling `pr-burst-guard` open.
- **#913** `guard-shared-tree.sh:51` doesn't exempt `-C <worktree>`-targeted git ops (false-deny) unlike the parity helper in `guard-head-drift.sh`; `SMATCHET_ALLOW_SHARED_SWITCH=1` overrides.
- **#911** `test-config-globs.sh:72` process-substitution helper crash isn't caught by `set -e` → loop reads 0 globs → PASS (fails OPEN vs documented fail-CLOSED). Capture into a var + check status.
- **#909** `build.md:31` broken ref `scripts/dev/build_and_run.ps1` → `scripts/dev/local/build_and_run.ps1`.
- **#908** `CMakeLists.txt:664` sol2 RE-RUN CLEANUP group is dead (PRIMARY patch FATALs first on a double-appended tree); harmless (SHA-pin re-fetches fresh) but comment is wrong. Delete the dead group or reorder + fix comment.
- **#888** `docs/harness/pi/README.md:57` overstates "read-only enforced by tool scoping" — read-only agents with `shell` get `bash` (can write). Soften wording.
- **#887** `agents/_shared/workflows/pre-merge-review.js:106` `filter(Boolean)` destroys positional identity → on partial reviewer failure the judge mis-attributes code-review vs security-review punch lists. Reference `reviews[0]/[1]` directly.
- **#872** `followup-due-nudge.sh:186` unguarded `"${warns[@]}"` under `set -u` (bash<4.4) in the due-path; mirror line 195's `:-` guard. Dormant on supported toolchains.
- **#855** `build.md:19` broken refs `scripts/dev/build_and_run.ps1`/`build_standalone.ps1` → under `scripts/dev/local/`.
- **#853** `docs/adr/0016-…md:30` stale line-pin `OfflineQueueService.cpp:788` (write moved to :1008). Reference the symbol instead.
- **#814** `issue-sweep.sh:75` relabel verdict fires on missing-priority but apply only adds `bug` → perpetual no-op RELABEL inflating the acted count; `:7` header lists verdicts (`mirror-then-close`/`flag-stale`) the script never emits.
- (Plus the #810/#813/#814 MEDIUMs above each had adjacent doc-vs-code drift.)

**Recurring classes:** (a) gate scripts failing OPEN / false-exempting (#834/#918/#911/#915) — highest-value, undermines blocking gates; (b) stale doc line-pins + moved-script refs (#909/#855/#853/#914/#810/#813); (c) `set -u`/portability latent shell bugs (#872/#917). The gate-false-pass cluster (#834/#918) is worth prioritising — they let untested/uncovered code merge green.

## Batch 2 — PRs #926–946 (swept 2026-06-07)

20 PRs (#946,945,944,942,941,940,939,938,937,936,935,934,933,932,931,930,929,928,927,926). Net: **0 HIGH, 2 MEDIUM, doc-drift LOW cluster.** Fully superseded (nothing alive): #941, #936, #929. Clean: #946, #945 (faithful behaviour-identical extraction — destruction order + ADR-0012 atomics verified), #944, #942, #939, #933, #927, #934.

### MEDIUM
- **#935 (e3996308)** — `docs/agent-rules/merge-gates.md:10` quotes the meant-to-block allow-list regex as `Coverage|Sanitizer|Bucket-`, but live `merge-gates.sh:365` is `Coverage|Sanitizer|Bucket-|Perf PR-fast` (the 4th pattern added later by #942). A reader concludes a red `Perf PR-fast` is non-blocking when it actually blocks — dangerous doc-vs-code drift on a merge-gate. Same omission (LOW) at `merge-gates.sh:9` header comment and `AGENTS.md:49`. **Fix:** append `|Perf PR-fast` (or soften to "e.g.") at all three sites; consider a selftest asserting the regex literal mirrors into the docs.
- **#928 (394746a8)** — `Source/Core/src/Tracker/CONTEXT.md` documents as *live data-model facts* terms that exist nowhere in `Source/` on develop: `:43-47` `TrackerActivityEntry` + `GroupMemberCache`/"group roster" (Slice 2 never landed, gated behind unshipped multi-grid), and `:26` claims `ITrackerCollaboration` "handles ... per-user activity" but the interface has no `FetchUserActivity` (the PR's own plan says no activity endpoint exists). Canonical leaf-doc describes vaporware → readers chase non-existent symbols. **Fix:** mark both as planned/forthcoming or revert the CONTEXT.md additions until the backend slice ships.

### LOW (notable)
- **#940 (af465eb8)** — `docs/adr/0018-multi-grid-pane-contexts.md:6` broken ref `docs/plans/multi-grid-tabs.md` → should be `docs/plans/shipped/multi-grid-tabs.md`; `:3` status still `proposed` though Slice 1 shipped; stale `AppController.h` line citations in the design addendum.
- **#937 (b5716262)** — `scripts/dev/perf-run.sh:152` inline JSON validator checks `data.rows` then top-level `rows`, inverted vs `perf-compare.py extract_rows()` (top-level first); on a malformed file carrying both, perf-run.sh PASSes while perf-compare reads `[]` → false PASS. Match the order.
- **#931 (27e9e428)** — `postmortems.md:269` "### Filed as … (P1, decision-pending)" stale (resolved option B, #933, per RESOLVED note above it); stale `merge-gates.sh:345` line citation.
- **#932 (5f2dd18b)** — `build-quality-velocity-hardening.md:196` status block lists #8/#13 "Parked" but impl-log (:175) records "UN-PARKED → GATE ARMED"; impl-log missing bullets for #920/#925/#926.
- **#930 (7531a53c)** — `session-guard-agnostic.md:75-78` nested-backtick markdown breaks the Perf-gates `N/A` block rendering.
- **#938 (09f4c791)** — `TicketSyncService.test.cpp:427` mislocated comment; `SpinUntil` 400 ms cap is a latent flake-watch (5 new dependents).
- **#926 (c9f0c9dc)** — `data_dependent_windows_smoke.test.cpp`: stale Views-Dashboard probe comment, `"SMAT-1"` vs `"SMAT-TEST-1"` comment mismatch, and `app==nullptr` logs SKIP but records PASS (vacuous-green if harness fails to boot) — `IM_CHECK(app!=nullptr)` would fail loudly.
- **#942 (3e381a8c)** — informational only: armed relative gate inert on 3/4 scenarios (calls<min_baseline_calls) + warmup-contaminated `emaAvgMs` baked into approved baselines (unused by current gate). Calibration-phase state, not a defect.

### Note on doc-drift recurrence
Several findings (#935, #931, #932, #934, #940) are the same class: a later PR changed code/status and left mirror docs (allow-list, postmortem status, plan status, ADR status) stale. Candidate standing gate: mirror-literal selftests + a "doc status vs shipped" check. (#934 itself flagged the #942-induced AGENTS.md staleness — same root as #935.)

## Batch 1 — PRs #947–951 (swept 2026-06-07)

Survivor coverage (alive/introduced at origin/develop): #951 610/610 · #950 1/1 ·
#949 ~305/306 · #948 690/690 · #947 281/284. Net: **1 HIGH, 0 other.**

### PR #948 (2e9a7fbf) — multi-grid Slice 1b: tickets_v2 namespacing migration
- **HIGH · still alive** — `Source/Core/src/AppController.cpp` `InitConfig` migration block (~L1214-1220): the one-time tickets_v2 copy migration stamps legacy rows with `NormalizeViewsBackendKey(backendType)` (the `Initialize` **param**), but the live read/write key is re-derived in `InitBackends` (`AppController.cpp:1344`) from `ConfigManager::Load().TrackerType` — which ignores the ephemeral `--backend-type`/`-b` CLI override (`StandaloneAppBootstrap.cpp`) and the embedder's `options.BackendType` (`SmatchetImGuiHost.cpp:636`). Launch e.g. `Smatchet -b Plane` once on a pre-1b DB whose persisted tracker is Jira → migration copies Jira rows into `tickets_v2` under `"Plane"`, **consumes the `cache_meta` flag permanently**, while the live path reads under `"Jira"` (empty): legacy cache stranded + wrong namespace polluted, never re-migrated.
  **Fix:** run the migration with the resolved live key *after* `InitBackends` re-stamps it (`focusedContext().CacheBackendKeyCopy()`), exactly as `RecreateLocalCacheDatabase` already does (`AppController.cpp:2132`). The 1218-1219 comment's "fixtures use fresh DBs" rationale covers only the env-factory case, not this CLI/embedder one.
  **Route:** user-visible (cached tickets vanish on upgrade for non-default backends) → GitHub Issue candidate (ADR-0014). Originally surfaced as CR-948-1 in the live PR review; this confirms it is **still unfixed on origin/develop**.

### PR #947 (7835dba3) — guard-head-drift worktree git -C + PowerShell
- Clean (no NEW bug in the surviving set). CR-947-1 (trailing-boundary regex) already **fixed by #956** → correctly excluded. CR-947-2 (space-in-`-C`-path false-block, fail-safe) already backlogged in `tooling.md`.

### PR #949 (f7411db7) — perf: per-scope p99Ms in snapshots
- Clean. Percentile math (`ceil(0.99n)` rank, in-bounds for all n), ring wraparound/bounds, and cold-path locking all verified correct on the surviving lines. (Some #949 perf lines were re-attributed to the #963 100 Hz change and excluded.)

### PR #950 (fef198e4) — config strict=false
- Clean. Sole survivor `project.config.json` `branch_protection.strict: false` — valid JSON, matches the documented merge-throughput decision; required-contexts lists unchanged.

### PR #951 (258116f2) — multi-grid Slice 1c: pending-queue BackendKey + replay
- Clean. All SQLite column↔bind index orderings verified after the inserted `backend_key`; migration idempotent/transactional/empty-key-guarded; replay filter never replays against a wrong backend nor drops rows. (Earlier live-review CR-951-1 was a *verify* item about the dead-letter restore UI path; the surviving cache path `RestoreDeadPendingCreate` re-queues under the original key correctly.)
