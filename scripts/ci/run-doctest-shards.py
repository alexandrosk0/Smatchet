#!/usr/bin/env python3
"""Run a doctest executable as several processes at once and prove that every test case ran.

The cases are cut into ranges with doctest's own --first / --last, in its usual order, and
a fixed number of ranges run at a time. Each range gets a temp folder of its own, because
the tests build their file names from the temp folder and a clock.

The run passes only if every range exits 0 and reports exactly as many finished cases as it
was given, and the ranges add up to what `--count` says. A crashed, hung or empty range is a
failure. Exit code: 0 all cases ran and passed, 1 otherwise.
"""
import argparse
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

COUNT = re.compile(r"unskipped test cases passing the current filters: +(\d+)")
# What `--duration=true` prints after each case. A test may leave its own output on the line.
CASE = re.compile(r"(\d+\.\d{6}) s: (.*)")
# `--duration=true` also prints this above every case; only a failed range needs it.
HEADER = re.compile(r"^=+\n.+\n(?:TEST SUITE: .*\n)?TEST CASE: .*\n+", re.MULTILINE)


def count_cases(exe):
    run = subprocess.run([exe, "--count", "--no-colors=true"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    text = run.stdout.decode("utf-8", "replace")
    found = COUNT.search(text)
    if run.returncode != 0 or not found or int(found.group(1)) == 0:
        sys.exit(f"{text}\nFAIL: {exe} --count exited {run.returncode} and named no test cases")
    return int(found.group(1))


def ranges(total, shards):
    """Contiguous, 1-based, inclusive ranges that cover 1..total once."""
    shards = min(shards, total)
    edges = [total * i // shards for i in range(shards + 1)]
    return [(edges[i] + 1, edges[i + 1]) for i in range(shards)]


def run_range(exe, first, last, deadline):
    """Returns (error or None, seconds, [(case seconds, name)], output)."""
    temp = tempfile.mkdtemp(prefix="doctest-shard-")
    env = dict(os.environ, TEMP=temp, TMP=temp, TMPDIR=temp)
    command = [exe, f"--first={first}", f"--last={last}", "--duration=true", "--no-colors=true"]
    start = time.monotonic()
    with tempfile.TemporaryFile() as out:
        process = subprocess.Popen(command, stdout=out, stderr=subprocess.STDOUT, env=env)
        try:
            code = process.wait(timeout=max(0.0, deadline - start))
            error = None if code == 0 else f"exit code {code}"
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            error = "still running at the time limit"
        seconds = time.monotonic() - start
        out.seek(0)
        text = out.read().decode("utf-8", "replace").replace("\r\n", "\n")
    shutil.rmtree(temp, ignore_errors=True)
    cases = [(float(m.group(1)), m.group(2)) for m in CASE.finditer(text)]
    if error is None and len(cases) != last - first + 1:
        error = f"{len(cases)} of {last - first + 1} cases reported an end"
    return error, seconds, cases, text if error else CASE.sub("", HEADER.sub("", text))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("exe")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 1, help="ranges running at once")
    parser.add_argument("--shards", type=int, default=0, help="number of ranges (default: 4 per job)")
    parser.add_argument("--timeout-minutes", type=float, default=30, help="limit for the whole run")
    args = parser.parse_args()
    if args.jobs < 1 or args.shards < 0:
        parser.error("--jobs must be at least 1 and --shards must not be negative")

    exe = os.path.abspath(args.exe)
    start = time.monotonic()
    deadline = start + args.timeout_minutes * 60
    total = count_cases(exe)
    parts = ranges(total, args.shards or 4 * args.jobs)

    finished, failed = [], []
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        started = {pool.submit(run_range, exe, first, last, deadline): (first, last) for first, last in parts}
        for future in concurrent.futures.as_completed(started):
            first, last = started[future]
            error, seconds, cases, output = future.result()
            finished += cases
            print(f"::group::cases {first}-{last}: {error or 'passed'}, {seconds:.0f} s")
            print("\n".join(line for line in output.splitlines() if line.strip()))
            print("::endgroup::", flush=True)
            if error:
                failed.append(f"cases {first}-{last}: {error} (repeat with --first={first} --last={last})")

    print("Slowest cases:")
    for seconds, name in sorted(finished, reverse=True)[:15]:
        print(f"  {seconds:7.1f} s  {name}")
    print(f"{len(finished)} of {total} test cases ran in {len(parts)} shards, {args.jobs} at a time, "
          f"{(time.monotonic() - start) / 60:.1f} min ({sum(s for s, _ in finished) / 60:.1f} min of test time)")
    if len(finished) != total and not failed:
        failed.append("the shards do not add up to the number of test cases")
    for line in failed:
        print(f"::error::{line}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.exit(main())
