"""Drives the pile through everything a person can cause and collects the cost of every frame."""

import json
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import sys
import time

COPY, SAVE, REMOVE = "action4", "action5", "action6"
BACK, FIELD = "part5.0.0", "part7.0.0"
SKINS = ["spines", "pills", "one-bit", "roll", "liquid-glass", "water"]
FIELDS = "end wall cpu instructions faults commits damage raster pixels buffers".split()


def table(paths):
    rows = {}
    for path in paths:
        for look, scale, size, build, name, passes in json.loads(Path(path).read_text())["rows"]:
            row = rows.setdefault((SKINS.index(look), scale, size, name), {})
            row.setdefault(build, []).append(passes)
    print("CPU in ms, instructions in millions, pixels in thousands. A frame is one pass of the loop that committed.")
    print(f"{'':52}{'frames':>7}{'median':>8}{'p95':>7}{'instr':>8}{'faults':>7}{'raster':>7}{'damage':>7}{'wall':>7}")
    for (skin, scale, size, name), builds in rows.items():
        for build in sorted(builds):
            actions = builds[build]
            frames = [dict(zip(FIELDS, f)) for passes in actions for f in passes if f[5] or name.startswith("drag")]
            if not frames:
                continue

            def middle(key, unit):
                return statistics.median(f[key] for f in frames) / unit

            cpu = sorted(f["cpu"] / 1e6 for f in frames)
            label = f"{SKINS[skin]:13}{scale:<5}{size:7}{name:21}{build:5}"
            print(
                f"{label:52}{len(frames)/len(actions):7.1f}{statistics.median(cpu):8.2f}"
                f"{cpu[min(len(cpu)-1, int(.95*len(cpu)))]:7.2f}{middle('instructions', 1e6):8.2f}"
                f"{middle('faults', 1):7.0f}{middle('raster', 1e3):7.0f}{middle('damage', 1e3):7.0f}"
                f"{middle('wall', 1e6):7.2f}"
            )
    for path in paths:
        print("\n".join(json.loads(Path(path).read_text())["notes"]))


if __name__ == "__main__" and sys.argv[1] == "table":
    table(sys.argv[2:])
    sys.exit()

from selector import Drag, SCALE, ctl  # noqa: E402
from snip import recent, rot  # noqa: E402

W, H = 1280, 720
LOOK = sys.argv[1]
STORE = Path(os.environ["XDG_CACHE_HOME"]) / "rotulus"
CONFIG = Path(os.environ["ROTULUS_CONFIG"])
LOG, PLACES = Path("passes"), Path("passes.places")


def passes():
    return [list(map(int, line.split())) for line in LOG.read_text().splitlines()] if LOG.exists() else []


class Run:
    def __init__(self, pointer, build, size, rows, notes):
        self.p, self.build, self.size, self.rows, self.notes = pointer, build, size, rows, notes
        shutil.rmtree(STORE)
        shutil.copytree("store", STORE)
        CONFIG.write_text(f'[shelf]\nskin = "{LOOK}"\nsize = "{size}"\n[snip]\nnotify = false\ncopy = "none"\n')
        for path in (LOG, PLACES):
            path.unlink(missing_ok=True)
        self.p.position(5, 5)
        self.app = subprocess.Popen([f"./{build}/rotulus", "shelf"], env=dict(os.environ, BENCH_LOG=str(LOG)))
        while not PLACES.exists():
            time.sleep(0.02)
        time.sleep(0.25)

    def act(self, name, settle, do, *args):
        before = len(passes())
        do(*args)
        time.sleep(settle)
        new = passes()[before:]
        if name:
            self.rows.append((LOOK, SCALE, self.size, self.build, name, new))
        return new

    def places(self):
        lines = [line.split(" ") for line in PLACES.read_text().splitlines()]
        return {name: tuple(map(int, box)) for name, *box in lines}

    def to(self, name, dx=0, dy=0):
        end = time.monotonic() + 3
        while name not in (places := self.places()) and time.monotonic() < end:
            time.sleep(0.02)
        left, top, _, _ = places["surface0"]
        x, y, w, h = places[name]
        self.p.position(left + x + w // 2 + dx, top + y + h // 2 + dy)

    def button(self, down):
        self.p.event(2, 272, down)

    def close(self, name=None):
        self.act(name, 0.42, self.p.position, 5, 5)

    def open(self, name=None):
        self.act(name, 0.16, self.to, "pile0")

    def reopen(self):
        self.close("closing")
        self.open("opening")

    def click(self, name, target, settle):
        """The row NAME holds what the release causes."""
        self.act("pointing" if target.startswith("part") else None, 0.03, self.to, target)
        self.act("press", 0.05, self.button, 1)
        self.act(name, settle, self.button, 0)

    def usage(self, state):
        time.sleep(0.3)
        maps = Path(f"/proc/{self.app.pid}/smaps").read_text()
        anon = sum(map(int, re.findall(r"\nAnonymous:\s+(\d+)", maps)))
        parts = re.split(r"\n(?=[0-9a-f]+-)", maps)
        shared = sum(int(re.search(r"\nRss:\s+(\d+)", m)[1]) for m in parts if "ush-layer-cpu" in m)
        before, cpu = len(passes()), Path(f"/proc/{self.app.pid}/schedstat").read_text().split()[0]
        time.sleep(0.7)
        idle = int(Path(f"/proc/{self.app.pid}/schedstat").read_text().split()[0]) - int(cpu)
        self.notes.append(
            f"{LOOK:13}{SCALE:<5}{self.size:7}memory and idle, {state:14}{self.build:5} heap {anon:6} KiB"
            f"  buffers {shared:6} KiB  passes {len(passes())-before}  {idle/1e6:.2f} ms"
        )

    def pile(self):
        self.usage("never opened")
        self.open("first opening")
        time.sleep(0.4)
        for _ in range(4):
            self.reopen()
        cards = [name for name in self.places() if name.startswith("card")]
        for i in range(8):
            self.act("other picture", 0.06, self.to, cards[(i * 2 + i // 4) % len(cards)])
        self.reopen()
        self.act(None, 0.15, self.to, cards[0])
        for i in range(10):
            new = self.act("other action", 0.16, self.to, [COPY, SAVE, REMOVE, SAVE][i % 4])
            drawn = [f for f in new if f[5]]
            self.rows[-1] = self.rows[-1][:5] + (drawn[:1],)
            if drawn[1:]:
                self.rows.append(self.rows[-1][:4] + ("glide", drawn[1:]))
        self.reopen()
        for i in range(8):
            self.act("wheel", 0.06, self.p.event, 3, 0, (15 if i < 4 else -15) << 8 & 0xFFFFFFFF)
        if self.size == "medium":
            self.usage("open")
            self.act("caption leaving", 3.6, lambda: None)

    def actions(self):
        self.reopen()
        self.act(None, 0.12, self.to, "card0")
        self.click(None, COPY, 0)
        self.act("action result", 1.9, lambda: None)
        self.reopen()
        self.act(None, 0.12, self.to, "card1")
        for _ in range(2):
            self.click("removal", REMOVE, 0.45)

    def card(self):
        self.reopen()
        self.click("card opening", "settings0", 0.2)
        for i in range(4):
            self.act("pointing", 0.04, self.to, f"part6.5.{i}")
        for _ in range(2):
            for part in ("part6.3.1", "part6.3.0", "part6.5.1", "part6.5.0"):
                self.click("control", part, 0.1)
        if LOOK == "spines":
            self.act(None, 0.05, self.to, FIELD)
            self.act("press", 0.05, self.button, 1)
            for i in range(12):
                self.act("picker", 0.03, self.to, FIELD, 8 * i, 2 * i)
            self.act(None, 0.12, self.button, 0)
        mine = ["small", "medium", "large"].index(self.size)
        for value in ((mine + 1) % 3, mine):
            self.click("size", f"part6.2.{value}", 0.15)
        for value in (2, 3):
            self.click("corner", f"part6.4.{value}", 0.2)
        other = (SKINS.index(LOOK) + 1) % len(SKINS)
        self.click(None, f"part6.0.{other}", 0.3)
        self.click("look", f"part6.0.{SKINS.index(LOOK)}", 0.3)
        self.click("card closing", BACK, 0.2)

    def events(self):
        self.close()
        self.act("new picture", 0.7, snip, 5)
        self.act("clearing", 0.05, rot, "shelf", "--hide")
        self.act("after clearing", 0.1, rot, "shelf", "--show")
        self.open()
        self.act(None, 0.12, self.to, "card0")
        for name, place in (("drag one", "card0"), ("drag all", "pile0")):
            self.act(None, 0.1, self.to, place)
            self.act(None, 0.05, self.button, 1)
            self.act(name, 0.05, self.to, place, -20)
            self.act(None, 0.1, self.p.position, 300, 300)
            self.button(0)
            time.sleep(0.5)
            self.open()

    def end(self):
        self.close()
        time.sleep(0.4)
        self.usage("just closed")
        time.sleep(10)
        self.usage("closed again")
        self.open("late opening")
        self.app.terminate()
        self.app.wait()


def snip(i):
    shapes = [(320, 240), (320, 200), (320, 500), (240, 320), (400, 300)]
    rot("snip", "--geometry", "%d,%d %dx%d" % (40 + i * 37 % 300, 60 + i * 23 % 90, *shapes[i % 5]))


def main():
    mode = f"{int(W * SCALE)}x{int(H * SCALE)}@60"
    ctl("eval", f'hl.monitor({{output="WAYLAND-1",mode="{mode}",position="0x0",scale={SCALE}}})')
    time.sleep(0.6)
    client = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    client.stdout.readline()
    pointer = Drag(W, H)
    pointer.position(5, 5)
    CONFIG.write_text('[shelf]\nenabled = false\n[snip]\nnotify = false\ncopy = "none"\n')
    for i in range(14):
        snip(i)
    assert len(recent()) == 14
    shutil.copytree(STORE, "store")
    rows, notes = [], []
    for size in sys.argv[2].split(","):
        for build in ("base", "new"):
            if not Path(build).exists():
                continue
            run = Run(pointer, build, size, rows, notes)
            run.pile()
            run.actions()
            run.card()
            if size == "medium":
                run.events()
            run.end()
    Path("results.json").write_text(json.dumps(dict(rows=rows, notes=notes)))


main()
