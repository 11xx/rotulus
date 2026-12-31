"""desktop.py HARNESS [--all | --speed] [--jobs N] [NAME...]: runs the command in nested desktops, many at once.

Without an option each look and each part runs once, at one of the scales. --all takes every look at every scale. --speed
times the parts that have limits one after the other, for a machine with nothing else to do: beside other work only the
results count. NAME selects runs whose name contains it. Every run leaves its files in build/desktop/RUN. A few that fail are tried once more alone, and named at the end.
"""

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

LOOKS = ["spines", "pills", "one-bit", "roll", "liquid-glass", "water"]
SCALES = ["1", "1.25", "2"]
OUT = Path("build/desktop")
RETRIES = 4
START = 0.6  # seconds between the first desktops, which are slowest while they start
SELECT = ["build/rotulus", "build/e2e/scroll_client", "tests/e2e/snip.py", "tests/e2e/selector.py", "tests/e2e/verify.py"]
MONITORS = [*SELECT, "tests/e2e/monitors.py"]
ENDING = [*SELECT, "tests/e2e/ending.py", "tests/e2e/tray.py"]
BENEATH = [*SELECT, "tests/e2e/beneath.py"]
SHELF = ["build/shelf/rotulus", "build/shelf/receiver", *SELECT[1:]]
SHELF += ["tests/e2e/shelf.py", "tests/e2e/settings.py", "tests/text_fake.py"]
STREAM = ["build/stream/pattern_client", "build/stream/test_stream"]


def shelf(look, scale, part, glass=False):
    script = "settings" if part.startswith("settings-") else "shelf"
    files = SHELF + ([os.environ["GLASS"]] if glass else [])
    args = [look, part.removeprefix("settings-")] + ["glass"] * glass
    return "-".join([look, scale, part] + ["glass"] * glass), f"tests/e2e/{script}.sh", scale, files, args


def beneath(scale):
    return f"beneath-{scale}", "tests/e2e/snip.sh", scale, BENEATH, ["beneath"]


def basics(scale):
    yield f"stream-{scale}", "tests/stream/run.sh", scale, STREAM, ["./pattern_client", "./test_stream"]
    yield f"selector-{scale}", "tests/e2e/snip.sh", scale, SELECT, ["selector"]


def usual():
    """The longest first."""
    yield shelf("spines", "2", "actions")
    yield shelf("roll", "1", "actions")
    yield shelf("one-bit", "2", "removal")
    yield shelf("liquid-glass", "1", "removal")
    yield "snip", "tests/e2e/snip.sh", "1", SELECT, []
    yield "snip-ways", "tests/e2e/snip.sh", "1", SELECT, ["ways"]
    yield shelf("water", "1.25", "settings-choices")
    for look, scale in zip(LOOKS, ["1.25", "1.25", "1", "2", "1", "1.25"]):
        yield shelf(look, scale, "pixels")
    for look, scale in [("spines", "1"), ("water", "1.25"), ("one-bit", "2")]:
        yield shelf(look, scale, "stop")
    for look, scale in [("spines", "1.25"), ("roll", "1"), ("liquid-glass", "2")]:
        yield shelf(look, scale, "carry")
    yield from basics("1")
    yield from basics("1.25")
    yield "monitors", "tests/e2e/snip.sh", "1.25", MONITORS, ["monitors"]
    yield "ending", "tests/e2e/snip.sh", "1", ENDING, ["ending"]
    yield beneath("1.25")
    yield beneath("2")
    yield shelf("spines", "1", "text")
    yield shelf("one-bit", "1.25", "settings-capture")
    yield shelf("liquid-glass", "1", "settings-small")
    yield shelf("spines", "1", "settings-reader")
    yield shelf("pills", "1", "actions")
    yield shelf("water", "1.25", "settings-alone")
    yield shelf("spines", "1.25", "settings-programs")
    yield "scroll", "tests/e2e/run.sh", "1", SELECT[:2], ["/tmp/out/rotulus", "/tmp/out/scroll_client"]


def every():
    yield from usual()
    yield beneath("1")
    for part in ["actions", "removal", "pixels", "text", "stop", "carry"]:
        for scale in SCALES:
            for look in LOOKS:
                yield shelf(look, scale, part)
    for look in LOOKS:
        yield shelf(look, "1", "settings-programs")
    for look, runs in {
        "spines": ["1 choices", "1 capture", "1 small", "1 reader", "1 alone", "1.25 choices", "2 choices"],
        "pills": ["1 choices", "2 capture", "1 small", "1 alone"],
        "one-bit": ["1.25 capture", "2 capture", "1 small", "2 alone"],
        "roll": ["1 capture", "1.25 capture", "1 small", "1 alone"],
        "liquid-glass": ["1 choices", "2 capture", "1 small", "1 alone"],
        "water": ["1.25 choices", "1 capture", "1 small"],
    }.items():
        for scale, part in map(str.split, runs):
            yield shelf(look, scale, "settings-" + part)
    if os.environ.get("GLASS"):
        for look in ["liquid-glass", "water"]:
            yield shelf(look, "1.25", "pixels", True)
            yield shelf(look, "2", "actions", True)
            yield shelf(look, "1.25", "settings-capture", True)


def speed():
    yield from basics("1")
    yield from basics("1.25")
    yield shelf("spines", "1", "pixels")
    yield shelf("spines", "1", "settings-capture")


def run(harness, job, timed, delay):
    name, script, scale, files, args = job
    time.sleep(delay)
    out = OUT / name
    shutil.rmtree(out, ignore_errors=True)
    (out / "tests").mkdir(parents=True)
    for file in files:
        shutil.copy2(file, out / ("tests" if file.endswith(".py") else "."))
    if not timed:
        (out / "beside-others").touch()
    began = time.monotonic()
    env = dict(os.environ, NESTED_SCALE=scale, NESTED_TIMEOUT="120")
    with (out / "results").open("wb") as results:
        ok = subprocess.run([harness, script, out, *args], env=env, stdout=results, stderr=results).returncode == 0
        if ok and name == "scroll":
            check = [sys.executable, "tests/e2e/verify.py", "build/rotulus", out / "run"]
            ok = subprocess.run(check, stdout=results, stderr=results).returncode == 0
    print(f"{'passed' if ok else 'FAILED'} {time.monotonic() - began:5.1f} s  {name}", flush=True)
    return ok


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("harness")
    kind = parser.add_mutually_exclusive_group()
    kind.add_argument("--all", action="store_true")
    kind.add_argument("--speed", action="store_true")
    parser.add_argument("--jobs", type=int, default=os.cpu_count())
    parser.add_argument("names", nargs="*")
    args = parser.parse_args()
    jobs = {job[0]: job for job in (every() if args.all else speed() if args.speed else usual())}
    if args.names:
        jobs = {name: job for name, job in jobs.items() if any(part in name for part in args.names)}
    if not jobs:
        sys.exit("no run has such a name")
    began = time.monotonic()
    with ThreadPoolExecutor(1 if args.speed else args.jobs) as pool:
        passed = list(pool.map(lambda i, job: run(args.harness, job, args.speed, i * START if i < args.jobs else 0), *zip(*enumerate(jobs.values()))))
    failed = [name for name, ok in zip(jobs, passed) if not ok]
    for name in failed:
        print(f"\n== {OUT / name}\n" + (OUT / name / "results").read_text(errors="replace")[-3000:])
    # A test gives the desktop a fixed time in places, which a machine that is too busy can use up.
    again = [] if args.speed else failed[:RETRIES]
    if again:
        print("\nOnce more with nothing beside them:", flush=True)
        failed = [name for name in failed if name not in again or not run(args.harness, jobs[name], False, 0)]
    first = f", {len(again)} of them tried twice: {' '.join(again)}" if again else ""
    print(f"{len(jobs) - len(failed)} of {len(jobs)} passed in {time.monotonic() - began:.0f} s{first}")
    sys.exit(bool(failed))


if __name__ == "__main__":
    main()
