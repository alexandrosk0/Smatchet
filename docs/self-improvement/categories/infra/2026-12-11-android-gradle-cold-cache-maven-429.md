# Android APK lane downloads its whole Gradle classpath cold on every PR, so a Maven Central 429 reddens unrelated PRs

- **Category**: infra
- **Priority**: P2
- **Date**: 2026-12-11
- **Observed on**: alexandrosk0/Smatchet#2690, #2701 and #2688 on 2026-12-11. `Mobile — Android APK (Gradle assembleDebug arm64-v8a)` and `Mobile — Android emulator smoke` failed resolving the AGP classpath and the Robolectric test artifacts: Maven Central (`repo.maven.apache.org`) answered HTTP 429 Too Many Requests for every `.pom`, e.g. `Could not resolve org.jetbrains.kotlin:kotlin-stdlib-jdk8:1.9.20`. None of the three PRs touches a mobile, Android or Gradle file. The one allowed re-run failed the same way on #2688.
- **Status**: applied — fixed by the `claude/android-gradle-cache-warm` PR: the android-gradle-cache-warm workflow seeds both Android lane entries on develop (push + Mon/Thu schedule + dispatch), Robolectric's android-all jar resolves through Gradle (robolectric-deps.properties), and the warm-up retries dependency downloads with backoff on 429. Drift gate: `scripts/dev/test-android-gradle-cache-drift.sh`.

## What happened

The job has a `Cache Gradle dependencies` step (`actions/cache` on `~/.gradle/caches` + `~/.gradle/wrapper`, key from the AndroidApp Gradle files). That cache is never warm for a PR:

- The Mobile lanes skip on develop pushes, so develop never saves the cache.
- A GitHub Actions cache saved on one PR's ref is visible only to that ref and to the base branch. It is not visible to other PRs.

So every PR that triggers the lane resolves the full AGP classpath and Robolectric's runtime artifacts cold from Maven Central. When Maven Central rate-limits the hosted runners' egress, every such PR goes red at once, and the merge gate blocks on a check the diff does not touch.

## Concrete next action

1. Warm the Gradle cache on develop: run the APK job's dependency-resolution step (e.g. `./gradlew --no-daemon dependencies` for the AGP classpath, plus the Robolectric fetch) on develop pushes or on a schedule, so the base-branch cache exists for every PR to restore from.
2. Make the Robolectric artifact fetch offline-capable: set `robolectric.offline=true` with the `android-all` jars resolved through Gradle, so they land in the Gradle cache instead of `MavenArtifactFetcher`'s direct HTTP download.
3. Optional: retry the resolve step with backoff on HTTP 429 before failing the job.

Same class (lanes that skip on develop hide environment breaks until a PR trips them): [`2026-11-19-mobile-lanes-ubuntu-26-04-port.md`](2026-11-19-mobile-lanes-ubuntu-26-04-port.md).
