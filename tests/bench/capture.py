"""Time a capture from key press to picture and pile. Every binary in bin/ takes turns, on synthetic content only.

Usage: capture.py select|shelf|commands [OUTPUTS] [RUNS]
"""

import json
import os
from pathlib import Path
import signal
import statistics
import subprocess
import sys
import time

from snip import Pointer

if os.environ.get("XDG_RUNTIME_DIR") != "/run/nested" or Path.cwd() != Path("/tmp/out"):
    raise RuntimeError("requires the nested Hyprland harness")

SCALE = float(os.environ["NESTED_SCALE"])
BINARIES = sorted(p.name for p in Path("bin").iterdir())
STORE = Path(os.environ["XDG_CACHE_HOME"]) / "rotulus/recent"
LOG = Path("/run/nested/events")
DRAWN = Path("drawn")


def ctl(*args):
    return subprocess.check_output(["hyprctl", *args])


def launch(binary, *args, **kwargs):
    LOG.write_text("")
    env = dict(os.environ, LD_PRELOAD=str(Path("probe.so").resolve()), CAPTURE_LOG=str(LOG))
    return subprocess.Popen(["./run", LOG, "bin/" + binary, *args], env=env, stdout=subprocess.PIPE, **kwargs)


def events():
    lines = [line.split(" ", 2) for line in LOG.read_text().splitlines()]
    return [(int(t), program, event) for t, program, event in lines]


def when(log, name, after=0, last=False):
    times = [t for t, program, event in log if event == name and t >= after and program in ("run", *BINARIES)]
    return times[-1 if last else 0] if times else None


def wait_for(name, seconds=5):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        found = when(events(), name)
        if found:
            return found
        time.sleep(0.002)
    raise AssertionError((name, events()))


class Table:
    def __init__(self):
        self.rows = {}

    def add(self, binary, name, value):
        if value is not None:
            self.rows.setdefault(name, {}).setdefault(binary, []).append(value)

    def cost(self, binary, name, log):
        instructions, faults, clock = next(e for t, p, e in log if e.startswith("cost")).split()[1:]
        self.add(binary, name + ", million instructions", int(instructions) / 1e6)
        self.add(binary, name + ", page faults", int(faults))
        self.add(binary, name + ", CPU ms", int(clock) / 1e6)

    def show(self, title):
        print(f"\n{title}, load {os.getloadavg()[0]:.1f}, median (95th percentile)")
        print("| " + " | ".join(["row", *BINARIES]) + " |")
        print("| --- |" + " ---: |" * len(BINARIES))
        for name, results in self.rows.items():
            cells = []
            for binary in BINARIES:
                v = sorted(results.get(binary, []))
                p95 = v[min(len(v) - 1, int(0.95 * len(v)))] if v else 0
                cells.append(f"{statistics.median(v):.2f} ({p95:.2f})" if v else "none")
            print("| " + " | ".join([name, *cells]) + " |")


def ms(end, start):
    return None if end is None or start is None else (end - start) / 1e6


class Drag(Pointer):
    def __init__(self, desktop):
        super().__init__()
        self.desktop = desktop

    def position(self, x, y):
        self.event(1, x, y, *self.desktop)

    def button(self, pressed):
        self.event(2, 272, pressed)


def select(pointer, table, binary, size, label):
    w, h = round(size[0] / SCALE), round(size[1] / SCALE)
    x, y = (0, 0) if size == (2560, 1440) else (40, 30)
    app = launch(binary, "--json")
    wait_for("listening")
    pointer.position(x, y)
    time.sleep(0.04)
    press = time.monotonic_ns()
    pointer.button(1)
    time.sleep(0.05)
    pointer.position(x + w - 1, y + h - 1)
    time.sleep(0.05)
    release = time.monotonic_ns()
    pointer.button(0)
    out, _ = app.communicate(timeout=10)
    assert app.returncode == 0
    item = json.loads(out)
    assert (item["width"], item["height"]) == size, item
    log = events()
    start = when(log, "start")
    table.add(binary, "start to connected", ms(when(log, "connected"), start))
    table.add(binary, "start to first dimmed commit", ms(when(log, "draw rotulus-select"), start))
    table.add(binary, "start to listening", ms(when(log, "listening"), start))
    table.add(binary, "press to first answer", ms(when(log, "draw rotulus-select", press), press))
    gone = when(log, "presented", release)
    captured = when(log, "frame destroy", release)
    published = when(log, "published", release)
    table.add(binary, f"{label} release to dimming gone", ms(gone, release))
    table.add(binary, f"{label} dimming gone to frame asked for", ms(when(log, "frame capture", release), gone))
    table.add(binary, f"{label} dimming gone to frame", ms(captured, gone))
    table.add(binary, f"{label} frame to published", ms(published, captured))
    table.add(binary, f"{label} release to published", ms(published, release))
    table.add(binary, f"{label} release to exit", ms(when(log, "exit"), release))
    table.cost(binary, label, log)


def outputs(count):
    ctl("eval", f'hl.monitor({{output="WAYLAND-1",mode="2560x1440@60",position="0x0",scale={SCALE}}})')
    width, height = round(2560 / SCALE), round(1440 / SCALE)
    if count > 1:
        ctl("eval", f'hl.monitor({{output="second",mode="2560x1440@60",position="{width}x0",scale={SCALE}}})')
        ctl("output", "create", "headless", "second")
    time.sleep(1)
    client = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    assert client.stdout.readline().startswith("READY 2560 1440 ")
    time.sleep(0.5)
    return client, Drag((width * count, height))


def fill(count):
    """Give the store COUNT more pictures, as a day of captures leaves it."""
    first = json.loads(subprocess.check_output(["bin/" + BINARIES[0], "--geometry", "0,0 64x64", "--json"]))
    source = Path(first["path"])
    for i in range(1, count):
        item = dict(first, id=f"{int(first['id']) - i:019}", file=f"rotulus-filled-{i}.png")
        folder = STORE / item["id"]
        folder.mkdir(mode=0o700)
        item["path"] = str(folder / item["file"])
        (folder / item["file"]).write_bytes(source.read_bytes())
        (folder / "item.json").write_text(json.dumps(item))


def quiet_shelf():
    for binary in BINARIES:
        subprocess.run(["pkill", "-x", binary], check=False)
    while b"namespace: rotulus-shelf" in ctl("layers"):
        time.sleep(0.02)


def select_rows(count, runs):
    client, pointer = outputs(count)
    subprocess.run(["bin/" + BINARIES[0], "config", "set", "shelf.enabled", "false"], check=True)
    table = Table()
    for size, label in (((480, 360), "480x360"), ((1920, 1080), "1920x1080"), ((2560, 1440), "2560x1440")):
        for _ in range(runs):
            for binary in BINARIES:
                select(pointer, table, binary, size, label)
    table.show(f"Selection, scale {SCALE}, {count} outputs")
    client.kill()


def drawn():
    return [int(line.split()[0]) for line in DRAWN.read_text().splitlines()] if DRAWN.exists() else []


def shelf_rows(count, runs):
    client, _ = outputs(count)
    table = Table()
    for _ in range(runs):
        for binary in BINARIES:
            for state in ("cold", "woken"):
                if state == "cold":
                    quiet_shelf()
                # A button that stays as it was draws nothing, so the second picture moves it.
                x, y = (100, 100) if state == "cold" else (220, 140)
                region = "%d,%d %dx%d" % tuple(round(v / SCALE) for v in (x, y, 1920, 1080))
                DRAWN.unlink(missing_ok=True)
                app = launch(binary, "--geometry", region, "--json")
                app.stdout.read()
                assert app.wait(timeout=5) == 0
                published = wait_for("published")
                button = wait_for("commit rotulus-scroll-button")
                end = time.monotonic() + 3
                while not any(t > published for t in drawn()):
                    assert time.monotonic() < end
                    time.sleep(0.005)
                time.sleep(0.15)
                log = events()
                first = min(t for t in drawn() if t > published)
                table.add(binary, f"{state} published to first thumbnail", ms(first, published))
                table.add(binary, f"{state} published to Scroll button", ms(
                    when(log, "commit rotulus-scroll-button", last=True), published))
                table.add(binary, f"{state} published to exit", ms(when(log, "exit"), published))
    quiet_shelf()
    table.show(f"Pile after a 1920x1080 picture, scale {SCALE}, {count} outputs")
    client.kill()


def command_rows(_, runs):
    table = Table()
    client, _ = outputs(1)
    subprocess.run(["bin/" + BINARIES[0], "config", "set", "shelf.enabled", "false"], check=True)
    fill(200)

    def measure(binary, name, *args, code=0):
        app = launch(binary, *args)
        app.stdout.read()
        assert app.wait(timeout=8) == code, (name, app.returncode)
        log = events()
        table.add(binary, f"{name}, ms", ms(when(log, "exit"), when(log, "start")))
        table.cost(binary, name, log)

    for _ in range(runs):
        for binary in BINARIES:
            measure(binary, "--version", "--version")
            measure(binary, "config get, unswept store", "config", "get", "shelf.skin")
            measure(binary, "config get", "config", "get", "shelf.skin")
            measure(binary, "status", "status", code=1)
            measure(binary, "recent list of 200", "recent", "list")
            measure(binary, "480x360 beside 200", "--geometry", "0,0 480x360")
            ready = Path("/run/nested/ready")
            ready.unlink(missing_ok=True)
            scroll = subprocess.Popen(["bin/" + binary, "scroll", "--foreground", "--no-overlay", "--geometry",
                                       "0,0 480x360", "--ready-file", ready], stdout=subprocess.DEVNULL)
            while not ready.exists():
                assert scroll.poll() is None
                time.sleep(0.005)
            measure(binary, "finish a scroll")
            assert scroll.wait(timeout=5) == 0
    table.show("Commands")
    client.kill()


if __name__ == "__main__":
    part, count, runs = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    signal.alarm(110)
    {"select": select_rows, "shelf": shelf_rows, "commands": command_rows}[part](count, runs)
