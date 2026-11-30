# The standalone bootstrap's log level before Initialize has no test

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-30
- **Status**: open

## What happened

Cache-hardening follow-ups W5 (`docs/plans/active/cache-hardening-followups.md`) makes `StandaloneAppBootstrap::InitAppAndPlugins` (`Source/Standalone/StandaloneAppBootstrap.cpp`) call `Logger::Instance().SetMinLevel(Logger::ParseLogLevelString(cfg.LogMinLevel, LogLevel::Info))` before `ctx.app->Initialize`. `Source/Core/src/Persistence/AGENTS.md` § Diagnosing with a Trace log depends on it: with `log_min_level: trace`, the `cache.open: path plan:` and startup-open lines are in the log. `tests/Core/CacheTraceLogging.posix.test.cpp` sets the level itself and drives the AppController test seams, so if the call is removed, moved after `Initialize`, or the config field is renamed, every test still passes.

## Concrete next action

Move the two calls into a small Core helper that takes the configured level string and the Initialize arguments (as an `AppController` member, so it adds no new `AppController.h` includer under the `app-controller-fan-in` gate), call it from the bootstrap, and add a doctest that runs it with `"trace"` on a headless `AppController` and checks a `cache.open: path plan:` line at Trace. This needs a test-safe `Initialize` (no network, no plugins), which no test has today; that is the cost that kept it out of W5.
