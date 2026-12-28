"""Time `rotulus text` on synthetic pictures, optionally beside an older build.

Usage: text.py BUILD [BASELINE] where each is a directory holding rotulus and providers/ppocr. The reader is enabled
once in a private data home under the cache directory. Builds alternate, so a busy machine slows both alike.
"""
import ctypes
import os
from pathlib import Path
import random
import resource
import statistics
import subprocess
import sys
import time

from PIL import Image, ImageDraw, ImageFont

WORDS = ("the train leaves at nine and quiet people walk along river streets while small boats pass under old "
         "bridges carrying bread letters paint 1984 2,750 rope glass (three) lamps; Winter: Open River-side").split()
SIZES = {"line": (420, 60), "paragraph": (900, 420), "screen": (2560, 1440), "wide": (3840, 2160),
         "long": (1000, 6000)}
ROUNDS = {"screen": 2, "wide": 1, "long": 2}


def picture(name, size):
    pick = random.Random(name)
    dark = name in ("screen", "wide")
    image = Image.new("RGB", size, "#1d2026" if dark else "white")
    draw = ImageDraw.Draw(image)
    for y in range(20, size[1] - 30, 34):
        font = ImageFont.truetype("DejaVuSans.ttf", pick.choice((14, 16, 16, 20)))
        for x in range(24, size[0] - 200, 860):
            text = ""
            limit = min(size[0] - x - 24, 800) * pick.choice((1, 1, 1, 0.6))
            while draw.textlength(more := (text + " " + pick.choice(WORDS)).strip(), font) < limit:
                text = more
            draw.text((x, y), text, font=font, fill="#d8dee9" if dark else "#202020")
    return image


def home(work, number, build):
    env = dict(os.environ, HOME=str(work), XDG_AI_HOME=str(work / f"ai{number}"), XDG_DATA_HOME=str(work / "data"),
               XDG_CONFIG_HOME=str(work / "config"), XDG_CACHE_HOME=str(work / "cache"),
               XDG_STATE_HOME=str(work / "state"), XDG_DATA_DIRS=str(work / "none"))
    listing = work / f"ai{number}/providers"
    listing.mkdir(parents=True, exist_ok=True)
    reader = build / "providers/ppocr"
    (listing / "ppocr.json").write_bytes(subprocess.run([reader, "--manifest", reader], check=True,
                                                        capture_output=True).stdout)
    return env


def reap():
    """Wait for readers that outlive the command, so that their work is counted."""
    while True:
        try:
            os.wait()
        except ChildProcessError:
            return


def main():
    become_parent_of_orphans = 36
    ctypes.CDLL(None).prctl(become_parent_of_orphans, 1, 0, 0, 0)
    os.umask(0o077)
    builds = [Path(arg).resolve() for arg in sys.argv[1:3]]
    work = Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache")) / "rotulus/bench-text"
    work.mkdir(parents=True, exist_ok=True)
    envs = [home(work, number, build) for number, build in enumerate(builds)]
    subprocess.run([builds[0] / "rotulus", "text", "--enable", "ppocr/tiny"], env=envs[0], check=True,
                   stderr=subprocess.DEVNULL)
    commands = {"providers": ["--providers"]}
    for name, size in SIZES.items():
        picture(name, size).save(work / f"{name}.png")
        commands[name] = [str(work / f"{name}.png"), "--provider", "ppocr/tiny", "--json"]
    print(f"{'':10} {'build':8} {'median ms':>9} {'worst':>7} {'CPU ms':>7}  (load {os.getloadavg()[0]:.0f})")
    for name, args in commands.items():
        times = [[] for _ in builds]
        outputs = set()
        for _ in range(ROUNDS.get(name, 5)):
            for number, build in enumerate(builds):
                before = resource.getrusage(resource.RUSAGE_CHILDREN)
                start = time.monotonic()
                done = subprocess.run([build / "rotulus", "text", *args], env=envs[number], check=True,
                                      stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
                wall = time.monotonic() - start
                reap()
                after = resource.getrusage(resource.RUSAGE_CHILDREN)
                cpu = after.ru_utime + after.ru_stime - before.ru_utime - before.ru_stime
                times[number].append((wall * 1000, cpu * 1000))
                outputs.add(done.stdout)
        for number, runs in enumerate(times):
            walls = sorted(wall for wall, _ in runs)
            print(f"{name:10} {'baseline' if number else 'this':8} {statistics.median(walls):9.0f} "
                  f"{walls[-1]:7.0f} "
                  f"{statistics.median(cpu for _, cpu in runs):7.0f}")
        assert len(outputs) == 1, f"{name}: the builds read different text"


main()
