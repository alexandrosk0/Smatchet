// UiThreadAffinity — low-layer UI-thread registry behind the close-gate-gaps Slice-1a
// Pillar-2 gate. Pins the contract the blocking wrappers (ConfigManager / P4RunCommand)
// rely on: after SetUiThread() registers a thread, IsOnUiThread()/WarnIfOnUiThread() are
// true on THAT thread and false on any other.
//
// Note on global state: the registry is process-global publish-once (mirroring
// AppController's uiThreadId_), so this test asserts the post-registration contract rather
// than the pre-registration fail-open (which is order-dependent across the doctest binary).
// SetUiThread() is idempotent for the same thread, so re-registering the doctest main
// thread here is safe regardless of whether an earlier test already registered it.

#include "UiThreadAffinity.h"

#include <doctest/doctest.h>

#include <future>
#include <thread>

TEST_CASE("UiThreadAffinity: registered thread is UI; other threads are not") {
    UiThreadAffinity::SetUiThread(); // register the doctest main thread as the UI thread

    CHECK(UiThreadAffinity::IsOnUiThread());
    // On the UI thread, the blocking-I/O guard warns and reports it did.
    CHECK(UiThreadAffinity::WarnIfOnUiThread("test:on-ui"));

    bool workerSawUi = true;
    bool workerWarned = true;
    std::thread worker([&]() {
        workerSawUi = UiThreadAffinity::IsOnUiThread();
        workerWarned = UiThreadAffinity::WarnIfOnUiThread("test:off-ui");
    });
    worker.join();

    // A worker thread is never the UI thread, so the guard is silent there.
    CHECK_FALSE(workerSawUi);
    CHECK_FALSE(workerWarned);
}

TEST_CASE("UiThreadAffinity: WarnIfOnUiThread tolerates a null context") {
    UiThreadAffinity::SetUiThread();
    // Must not crash on a null context string (defensive — wrappers pass string literals,
    // but the contract is null-safe).
    CHECK(UiThreadAffinity::WarnIfOnUiThread(nullptr));
}

TEST_CASE("UiThreadAffinity: ScopedAllowInlineRead silences the guard only while alive, only on its thread") {
    UiThreadAffinity::SetUiThread();
    {
        const UiThreadAffinity::ScopedAllowInlineRead allow;
        // A reviewed inline read on the UI thread is not reported...
        CHECK_FALSE(UiThreadAffinity::WarnIfOnUiThread("test:allowed-inline"));
        {
            // ...nesting keeps it silent...
            const UiThreadAffinity::ScopedAllowInlineRead nested;
            CHECK_FALSE(UiThreadAffinity::WarnIfOnUiThread("test:allowed-nested"));
        }
        // ...and the outer guard still holds after the inner one ends.
        CHECK_FALSE(UiThreadAffinity::WarnIfOnUiThread("test:allowed-outer"));
        // The thread is still the UI thread: the guard silences the warning, not the identity.
        CHECK(UiThreadAffinity::IsOnUiThread());
    }
    // Once the guard ends, every other UI-thread caller warns again.
    CHECK(UiThreadAffinity::WarnIfOnUiThread("test:after-guard"));
}

TEST_CASE("UiThreadAffinity: a guard on a worker does not hide a UI-thread violation") {
    UiThreadAffinity::SetUiThread();
    std::promise<void> guardTaken;
    std::promise<void> releaseGuard;
    std::shared_future<void> release = releaseGuard.get_future().share();
    std::thread worker([&guardTaken, release]() {
        const UiThreadAffinity::ScopedAllowInlineRead allow; // the worker's own guard
        guardTaken.set_value();
        release.wait(); // keep it alive while the UI thread checks
    });
    guardTaken.get_future().wait();
    // The depth is per thread: the worker's live guard must not silence the UI thread.
    const bool uiWarned = UiThreadAffinity::WarnIfOnUiThread("test:ui-while-worker-guarded");
    releaseGuard.set_value();
    worker.join();
    CHECK(uiWarned);
}
