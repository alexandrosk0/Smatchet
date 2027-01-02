#!/usr/bin/env python3
"""run-doctest-shards.py -- run a doctest executable as several processes at once, prove that
every test case ran, and always end with a verdict.

Used by the MSVC rig steps of sanitizer-nightly.yml and of the per-PR job sanitizer-asan in
build-and-test.yml. One process ran the instrumented rig in the nightly
until the step's time limit stopped it in the middle of its tests on three nights running
(Issue #3400): a stopped step prints no summary, so the lane could only report "no verdict".
Measured on the same runner (run 52209629381): 6452 cases took 27 minutes in one process and
13 minutes as 16 ranges, 4 at a time.

Usage:
    run-doctest-shards.py EXE [--jobs N] [--shards N] [--timeout-minutes M] [--warn-at-percent P]

The cases are cut into contiguous ranges with doctest's own --first / --last, in its usual
order, and --jobs ranges run at a time. Each range gets a temp folder of its own, because the
tests build their file names from the temp folder and a clock.

The time limit is for the whole run and is this script's own: give the calling step a longer
one, so that a rig that runs out of time is stopped here, where the output says which ranges
were still running and how to repeat them.

Stdout: one `::group::` per range (the full output of a range that did not pass; a passed range
without the per-case lines of --duration), the slowest cases, the totals, one `::error::` line
per range that did not pass, and last the line the caller reads:

    doctest-shards: verdict=<passed|test-failure|time-limit|no-verdict>

    passed        every range exited 0, reported an end for each case it was given and printed
                  doctest's summary with the number of cases `--count` named, and the ranges
                  add up to that number
    test-failure  every range that did not pass reached doctest's own summary
    time-limit    a range was still running, or had not started, when the time ran out
    no-verdict    a range ended without a summary (a crash, a sanitizer report, a rig that did
                  not start), reported fewer or more ends than cases, or the cases could not be
                  counted

The ranges are worked out at each run from what the executable's own `--count` says, so a test
case added to the rig is in a range the next time it runs; no range is written down anywhere.
A case doctest skips (`* doctest::skip()`) is in no range, as it is in no one-process run.

When ranges differ, the verdict is the last of these that applies. A sanitizer report is not
looked for here: the range's output is printed whole, and the caller knows its sanitizer.

A run that passed but used more than --warn-at-percent of its time limit (default 75) also
prints a `::warning::`, and the totals and slowest cases go to $GITHUB_STEP_SUMMARY when it is
set, so the growth of the rig can be seen before it reaches the limit.

Exit status: 0 for verdict=passed, 1 for any other verdict, 2 for a usage error.

Python 3, standard library only.
"""

import argparse
import collections
import concurrent.futures
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

PASSED, TEST_FAILURE, TIME_LIMIT, NO_VERDICT = "passed", "test-failure", "time-limit", "no-verdict"
# Later in the list wins when ranges end differently.
PRECEDENCE = (PASSED, TEST_FAILURE, TIME_LIMIT, NO_VERDICT)

SLOWEST_SHOWN = 15
# `--count` lists the cases and runs none; a rig that cannot do that in this time is not starting.
COUNT_TIMEOUT_S = 300.0
STOP_TIMEOUT_S = 30.0

COUNT = re.compile(r"unskipped test cases passing the current filters: +(\d+)")
SUMMARY = re.compile(r"^\[doctest\] test cases: +(\d+)", re.MULTILINE)
# What `--duration=true` prints after each case. A test may leave its own output on the line.
CASE = re.compile(r"(\d+\.\d{6}) s: (.*)")
# With `--duration=true` doctest prints a case's header before that line even when the case
# printed nothing. Only such a block is dropped; a header above a message or a warning stays.
QUIET_CASE = re.compile(
    r"^=+\n"
    r"[^\n]+\n"
    r"(?:DESCRIPTION: [^\n]*\n)?"
    r"(?:TEST SUITE: [^\n]*\n)?"
    r"[^\n]+\n"
    r"(?:  [^\n]*\n)*"
    r"(?:\nDEEPEST SUBCASE STACK REACHED \(DIFFERENT FROM THE CURRENT ONE\):\n(?:  [^\n]*\n)*)?"
    r"\n"
    r"\d+\.\d{6} s: [^\n]*\n",
    re.MULTILINE,
)

Result = collections.namedtuple("Result", "state error seconds cases output")


def stop(process):
    """Ends the process and what it started. A test that spawned a child must not outlive its range."""
    try:
        if os.name == "nt":
            subprocess.run(
                ["taskkill", "/F", "/T", "/PID", str(process.pid)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=STOP_TIMEOUT_S,
                check=False,
            )
        else:
            os.killpg(process.pid, signal.SIGKILL)
    except (OSError, subprocess.SubprocessError):
        pass  # Already gone, or the tree could not be walked: the kill below still ends the rig itself.
    try:
        process.kill()
        process.wait(timeout=STOP_TIMEOUT_S)
    except (OSError, subprocess.TimeoutExpired):
        pass  # Reported as stopped at the time limit either way; nothing more can be done to it.


def launch(command, out, env=None):
    """Starts the rig in a process group of its own, so stop() reaches its children on POSIX."""
    return subprocess.Popen(
        command,
        stdout=out,
        stderr=subprocess.STDOUT,
        stdin=subprocess.DEVNULL,
        env=env,
        start_new_session=os.name != "nt",
    )


def read_back(out):
    out.seek(0)
    return out.read().decode("utf-8", "replace").replace("\r\n", "\n")


def count_cases(exe, deadline):
    """Returns (number of cases, None) or (0, why they could not be counted)."""
    try:
        return _count_cases(exe, deadline)
    except OSError as problem:
        return 0, f"{exe} --count could not be run or read: {problem}"


def _count_cases(exe, deadline):
    with tempfile.TemporaryFile() as out:
        try:
            process = launch([exe, "--count", "--no-colors=true"], out)
        except OSError as problem:
            return 0, f"{exe} did not start: {problem}"
        try:
            code = process.wait(timeout=max(0.0, min(COUNT_TIMEOUT_S, deadline - time.monotonic())))
        except subprocess.TimeoutExpired:
            stop(process)
            return 0, f"{exe} --count was still running at its time limit\n{read_back(out)}"
        text = read_back(out)
    found = COUNT.search(text)
    if code != 0 or not found or int(found.group(1)) == 0:
        return 0, f"{exe} --count exited {code} and named no test cases\n{text}"
    return int(found.group(1)), None


def ranges(total, shards):
    """Contiguous, 1-based, inclusive ranges that cover 1..total once."""
    shards = max(1, min(shards, total))
    edges = [total * i // shards for i in range(shards + 1)]
    return [(edges[i] + 1, edges[i + 1]) for i in range(shards)]


def run_range(exe, total, first, last, deadline):
    """One range, start to verdict. Never raises for a file or process error: a range that
    could not be run or read is a range without a verdict, and the other ranges are still printed."""
    try:
        return _run_range(exe, total, first, last, deadline)
    except OSError as problem:
        return Result(NO_VERDICT, f"could not be run or read: {problem}", 0.0, [], "")


def _run_range(exe, total, first, last, deadline):
    start = time.monotonic()
    if start >= deadline:
        return Result(TIME_LIMIT, "not started before the time limit", 0.0, [], "")
    temp = tempfile.mkdtemp(prefix="doctest-shard-")
    env = dict(os.environ, TEMP=temp, TMP=temp, TMPDIR=temp)
    command = [exe, f"--first={first}", f"--last={last}", "--duration=true", "--no-colors=true"]
    state, error = PASSED, None
    try:
        with tempfile.TemporaryFile() as out:
            process = launch(command, out, env)
            try:
                code = process.wait(timeout=max(0.0, deadline - start))
            except subprocess.TimeoutExpired:
                stop(process)
                code = None
            seconds = time.monotonic() - start
            text = read_back(out)
    finally:
        shutil.rmtree(temp, ignore_errors=True)
    cases = [(float(found.group(1)), found.group(2)) for found in CASE.finditer(text)]
    summary = SUMMARY.search(text)
    if code is None:
        state, error = TIME_LIMIT, f"still running at the time limit, {len(cases)} of {last - first + 1} cases finished"
    elif code != 0:
        state, error = (TEST_FAILURE if summary else NO_VERDICT), f"exit code {code}"
    elif len(cases) != last - first + 1:
        state, error = NO_VERDICT, f"{len(cases)} of {last - first + 1} cases reported an end"
    elif not summary:
        state, error = NO_VERDICT, "exit code 0 without doctest's summary"
    elif int(summary.group(1)) != total:
        # doctest's summary counts every case of the executable, whatever the range.
        state, error = NO_VERDICT, f"its summary names {summary.group(1)} test cases, --count named {total}"
    return Result(state, error, seconds, cases, text if error else CASE.sub("", QUIET_CASE.sub("", text)))


def write_step_summary(lines):
    path = os.environ.get("GITHUB_STEP_SUMMARY")
    if not path:
        return
    try:
        with open(path, "a", encoding="utf-8") as summary:
            summary.write("\n".join(lines) + "\n")
    except OSError as problem:
        print(f"::warning::the step summary could not be written: {problem}")


def positive_int(text):
    value = int(text)
    if value < 1:
        raise argparse.ArgumentTypeError("must be at least 1")
    return value


def positive_minutes(text):
    value = float(text)
    if not 0 < value < float("inf"):
        raise argparse.ArgumentTypeError("must be a positive number of minutes")
    return value


def percent(text):
    value = float(text)
    if not 0 < value <= 100:
        raise argparse.ArgumentTypeError("must be above 0 and at most 100")
    return value


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("exe")
    parser.add_argument("--jobs", type=positive_int, default=os.cpu_count() or 1, help="ranges running at once")
    parser.add_argument("--shards", type=positive_int, default=None, help="number of ranges (default: 4 per job)")
    parser.add_argument("--timeout-minutes", type=positive_minutes, default=30.0, help="limit for the whole run")
    parser.add_argument(
        "--warn-at-percent", type=percent, default=75.0, help="warn when a passed run used more of its limit"
    )
    args = parser.parse_args()

    exe = os.path.abspath(args.exe)
    name = os.path.basename(exe)
    start = time.monotonic()
    limit_s = args.timeout_minutes * 60
    deadline = start + limit_s

    total, problem = count_cases(exe, deadline)
    if problem:
        print(problem)
        print("::error::the test cases could not be counted, so no range ran")
        print(f"doctest-shards: verdict={NO_VERDICT}", flush=True)
        return 1
    parts = ranges(total, args.shards or 4 * args.jobs)

    finished, failed, verdict = [], [], PASSED
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        started = {pool.submit(run_range, exe, total, first, last, deadline): (first, last) for first, last in parts}
        for future in concurrent.futures.as_completed(started):
            first, last = started[future]
            result = future.result()
            finished += result.cases
            verdict = max(verdict, result.state, key=PRECEDENCE.index)
            print(f"::group::cases {first}-{last}: {result.error or 'passed'}, {result.seconds:.0f} s")
            print("\n".join(line for line in result.output.splitlines() if line.strip()))
            print("::endgroup::", flush=True)
            if result.error:
                failed.append(f"cases {first}-{last}: {result.error} (repeat with --first={first} --last={last})")

    if len(finished) != total and not failed:
        verdict = NO_VERDICT
        failed.append("the ranges do not add up to the number of test cases")

    elapsed_s = time.monotonic() - start
    slowest = sorted(finished, reverse=True)[:SLOWEST_SHOWN]
    totals = (
        f"{len(finished)} of {total} test cases ran in {len(parts)} shards, {args.jobs} at a time, "
        f"{elapsed_s / 60:.1f} min of a {args.timeout_minutes:g} min limit "
        f"({sum(seconds for seconds, _ in finished) / 60:.1f} min of test time)"
    )
    print("Slowest cases:")
    for seconds, case in slowest:
        print(f"  {seconds:7.1f} s  {case}")
    print(totals)
    for line in failed:
        print(f"::error::{line}")
    if verdict == PASSED and elapsed_s > args.warn_at_percent / 100 * limit_s:
        print(
            f"::warning::{name} used {elapsed_s / 60:.1f} of its {args.timeout_minutes:g} minutes. "
            "Past the limit the run is stopped and fails: see the slowest cases above."
        )
    write_step_summary(
        [f"### {name}: {verdict}", "", totals, "", "Slowest cases:", "", "```"]
        + [f"{seconds:7.1f} s  {case}" for seconds, case in slowest]
        + ["```"]
    )
    print(f"doctest-shards: verdict={verdict}", flush=True)
    return 0 if verdict == PASSED else 1


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.exit(main())
