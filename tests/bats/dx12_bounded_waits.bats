#!/usr/bin/env bats
#
# dx12_bounded_waits.bats — how long the standalone DX12 renderer may wait for the GPU.
#
# The render loop and the shutdown wait on the UI thread. A GPU that never finishes a frame
# would hold that thread in an unlimited wait, and the app would not see a quit request.
#
# Build-free: a text check, because the DX12 half of the file compiles only on Windows. What a wait
# result leads to is tested in tests/Core/Dx12GpuWaitPure.test.cpp. This check does not see waits
# inside the vendored ImGui backend.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    BOOTSTRAP="${REPO_ROOT}/Source/Standalone/Dx12Bootstrap.cpp"
}

# waits <file>
# Prints `waits=<n> unlimited=<n>`: calls of WaitForSingleObject / WaitForMultipleObjects (and their
# Ex forms), and uses of INFINITE. `//` comments do not count. Exit 2 when the file holds no wait.
waits() {
    awk '
        {
            sub(/\/\/.*/, "")
            total += gsub(/WaitFor(Single|Multiple)Objects?(Ex)?\(/, "&")
            unlimited += gsub(/(^|[^A-Za-z0-9_])INFINITE([^A-Za-z0-9_]|$)/, "&")
        }
        END {
            if (total == 0) { print "parse rot: no wait was found"; exit 2 }
            printf "waits=%d unlimited=%d\n", total, unlimited
        }
    ' "$1"
}

@test "the standalone DX12 renderer never waits for the GPU without a limit" {
    run waits "$BOOTSTRAP"
    echo "$output"
    [ "$status" -eq 0 ]
    [ "$output" = "waits=2 unlimited=0" ]
}

# code <file>: the file without `//` comments, on one line, blanks squeezed.
code() { sed 's://.*::' "$1" | tr -s ' \n' ' '; }

@test "every shutdown of the renderer looks at the result: false leaves the window and ImGui alone" {
    # `Shutdown() == false` means the GPU still uses the objects, so the teardown after it must not run.
    local all
    all="$(code "${REPO_ROOT}/Source/Standalone/main.cpp") $(code "${REPO_ROOT}/Source/Standalone/StandaloneAppBootstrap.cpp")"
    [ "$(grep -o 'dx12->Shutdown()' <<<"$all" | wc -l)" -eq 4 ]
    [ "$(grep -oE 'if \((boot|ctx)\.dx12 && !(boot|ctx)\.dx12->Shutdown\(\)\) \{ return' <<<"$all" | wc -l)" -eq 3 ]
    [ "$(grep -oE 'released = ctx\.dx12->Shutdown\(\); ctx\.dx12\.reset\(\); if \(!released\) \{ return' <<<"$all" | wc -l)" -eq 1 ]
}

@test "a capture needs a frame of this pass, so a bug report never gets one from before the redaction" {
    local all
    all="$(code "$BOOTSTRAP")"
    # Refused before anything of the back buffer is read; set by Present alone; cleared by every NewFrame.
    grep -qE 'bool Dx12Bootstrap::CaptureBackbuffer\([^)]*\) \{ if \([^{]*\{ return false; \} if \(!d->PresentedThisPass \|\| [^{]*\{ return false; \}' <<<"$all"
    [ "$(grep -o 'PresentedThisPass = true' <<<"$all" | wc -l)" -eq 1 ]
    grep -qE 'void Dx12Bootstrap::NewFrame\(\) \{ if \([^{]*\{ return; \} d->PresentedThisPass = false;' <<<"$all"
}

@test "the frame of a report's screenshot is drawn redacted, and only such a picture leaves the app" {
    # The helpers are tested in tests/Core/ReportScreenshotRedaction.posix.test.cpp; this is where the app uses them.
    local host boot service dialog
    host="$(code "${REPO_ROOT}/Source/Standalone/main.cpp")"
    boot="$(code "${REPO_ROOT}/Source/Standalone/StandaloneAppBootstrap.cpp")"
    service="$(code "${REPO_ROOT}/Source/Core/src/Diagnostics/BugReportService.cpp")"
    dialog="$(code "${REPO_ROOT}/Source/Core/src/Ui/SmatchetBugReportUi.cpp")"
    # A frame counts as redacted only when the fonts were swapped, and its images go before it is drawn.
    grep -qF 'redactThisFrame = g_ui.requestRedactFontThisFrame && SmatchetPushRedactionFonts();' <<<"$host"
    grep -qF 'if (redactThisFrame) { SmatchetHideImagesForRedaction(drawData); } smatchet::ui::GuardImGuiDynamicTextures(drawData);' <<<"$host"
    grep -qF 'HandleScreenshotRequest(window, boot, redactThisFrame);' <<<"$host"
    # Any other frame is refused before the capture; the settled result carries the same answer.
    grep -qE 'if \(bugReportShot && !isRedacted\) \{ [^}]*\} else if \(CaptureFrameRgb\(' <<<"$host"
    grep -qF 'FinishBugReportShot(g_ui, screenshotPath, isRedacted, error);' <<<"$host"
    # The start-up loop redacts nothing, so it takes no picture for a report.
    grep -qE 'if \(g_ui\.requestScreenshotBugReport\) \{ [^}]*FinishBugReportShot\(g_ui, screenshotPath, false, error\); return; \}' <<<"${boot//\/\*isRedacted=\*\/}"
    # The report says what the capture said, and both ways to send it ask before they read the file.
    grep -qF 'opts.Censored = d.bugReportShotRedacted;' <<<"$dialog"
    grep -qE 'if \(HasScreenshotToSend\(opts\)\) \{ [^}]*ReadFileBytes\(opts\.ScreenshotAbsPath' <<<"$service"
    grep -qE 'HasScreenshotToSend\(opts\) \? UploadScreenshotAsset\(' <<<"$service"
    [ "$(grep -o 'ReadFileBytes(opts.ScreenshotAbsPath' <<<"$service" | wc -l)" -eq 1 ]
    [ "$(grep -o '= [^;]*UploadScreenshotAsset(' <<<"$service" | wc -l)" -eq 1 ]
}

@test "a resize that has to wait keeps the frames from being drawn" {
    local all
    all="$(code "$BOOTSTRAP")"
    grep -qE 'd->ResizePending = !d->WaitForIdle\([^;]*; if \(d->ResizePending \|\| [^{]*\{ return; \}' <<<"$all"
    grep -q 'DecideFrame(DeviceLost, ResizePending, slotFree, pacing)' <<<"$all"
}

@test "a failed resize never leaves a frame without render targets" {
    local all
    all="$(code "$BOOTSTRAP")"
    # Asked for again after ResizeBuffers, whatever that said, and nothing is drawn when there are none.
    grep -qE 'd->CleanupRenderTargets\(\); const HRESULT hr = d->SwapChain->ResizeBuffers\([^;]*; d->ResizePending = !d->CreateRenderTargets\(\);' <<<"$all"
    grep -q 'NeedsResize(width == d->Width && height == d->Height, d->HasRenderTargets)' <<<"$all"
    [ "$(grep -o 'HasRenderTargets = true' <<<"$all" | wc -l)" -eq 1 ]
    grep -q '::CleanupRenderTargets() { HasRenderTargets = false;' <<<"$all"
}

@test "a failed Present keeps its frame-latency signal, and a failed Signal is tried again" {
    # Without them the pacing object or the fence stays unsignalled for good, and nothing is drawn any more.
    local all
    all="$(code "$BOOTSTRAP")"
    grep -q 'if (FAILED(hr)) { d->HoldsPacingSignal = true;' <<<"$all"
    grep -q 'HoldsPacingSignal ? dx12wait::PacingWait::Signaled' <<<"$all"
    grep -q '!CheckDeviceLost() && !HoldsPacingSignal' <<<"$all" # and does not wait for another one
    grep -q 'if (SignalFailed) { SignalFailed = FAILED(CommandQueue->Signal(Fence.Get(), FenceLastSignaledValue));' <<<"$all"
}

@test "checker: a wait with a limit is not unlimited, and a comment does not count" {
    printf '%s\n' 'WaitForSingleObject(h, 50); // not INFINITE' 'WaitForMultipleObjectsEx(2, h, TRUE, INFINITE, FALSE);' \
        > "${BATS_TEST_TMPDIR}/a.cpp"
    run waits "${BATS_TEST_TMPDIR}/a.cpp"
    [ "$status" -eq 0 ]
    [ "$output" = "waits=2 unlimited=1" ]
}

@test "checker: a file without a wait is parse rot" {
    echo 'int x;' > "${BATS_TEST_TMPDIR}/none.cpp"
    run waits "${BATS_TEST_TMPDIR}/none.cpp"
    [ "$status" -eq 2 ]
}
