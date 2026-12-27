"""Exercise the built-in selector on synthetic nested outputs only."""

import json
import math
import os
from pathlib import Path
import subprocess
import threading
import time

from snip import Pointer, recent, rot, select_snip, wait_for_selector

SCALE = float(os.environ["NESTED_SCALE"])
NAMESPACE = b"rotulus-select"


def ctl(*args):
    return subprocess.check_output(["hyprctl", *args])


class Drag(Pointer):
    def __init__(self, width, height):
        super().__init__()
        self.desktop = (width, height)
        self.region = (80, 60, int(480 / SCALE), int(360 / SCALE))

    @property
    def geometry(self):
        return "%d,%d %dx%d" % self.region

    def position(self, x, y):
        self.event(1, x, y, *self.desktop)

    def drag(self, *, box=False, quick=False):
        x, y, w, h = self.region
        self.position(x, y)
        time.sleep(0.03)
        self.event(2, 272, 1)
        time.sleep(0.03)
        if not box:
            self.position(x + w - 1, y + h - 1)
            if not quick:
                time.sleep(0.04)
        start = time.monotonic_ns()
        self.event(2, 272, 0)
        return start

    def capture(self, references, **kwargs):
        item, elapsed = select_snip(self, namespace=NAMESPACE, **kwargs)
        assert item["geometry"] == self.geometry, (item["geometry"], self.geometry)
        assert Path(item["path"]).read_bytes() in references, "unexpected pixels"
        return elapsed

    def reference(self):
        return Path(rot("snip", "--geometry", self.geometry, "--copy", "none")).read_bytes()


def report(name, times, limit):
    p95 = sorted(times)[math.ceil(0.95 * len(times)) - 1]
    print(f"scale {SCALE} {name} {len(times)}/{len(times)} pixel exact, release to publication p95 {p95:.2f} ms")
    assert p95 < limit, times


def check_motion(client, pointer):
    def view(offset):
        client.stdin.write(f"VIEW 0 {offset}\n")
        client.stdin.flush()
        assert client.stdout.readline()

    references = set()
    for i in range(4):
        view(i * 32)
        time.sleep(0.05)
        references.add(pointer.reference())
    assert len(references) == 4

    stop = threading.Event()
    views = []

    def move():
        while not stop.is_set():
            view(len(views) % 4 * 32)
            views.append(time.monotonic())

    worker = threading.Thread(target=move)
    worker.start()
    try:
        times = []
        for i in range(20):
            start = len(views)
            times.append(pointer.capture(references, quick=i % 2 == 0))
            assert len(views) - start >= 2
        report("moving 480x360", times, 80)
    finally:
        stop.set()
        worker.join(timeout=3)
    assert not worker.is_alive()
    view(0)
    time.sleep(0.1)


def start(*args):
    app = subprocess.Popen(["./rotulus", *args, "--json"], stdout=subprocess.PIPE)
    wait_for_selector(app, NAMESPACE)
    return app


def check_controls(pointer, reference):
    before = recent()
    select_snip(pointer, namespace=NAMESPACE, cancel=True)
    assert recent() == before
    for by_signal in (False, True):
        before = recent()
        app = start("snip", "--copy", "none")
        pointer.position(90, 90)
        time.sleep(0.4)
        if by_signal:
            app.terminate()
        else:
            pointer.event(2, 273, 1)
            pointer.event(2, 273, 0)
        assert app.wait(timeout=4) == 130 and not app.stdout.read()
        assert recent() == before and NAMESPACE not in ctl("layers")
        assert pointer.reference() == reference

    app = start("snip", "--copy", "none")
    pointer.position(299, 239)
    time.sleep(0.05)
    pointer.event(2, 272, 1)
    pointer.position(100, 90)
    time.sleep(0.25)

    def ticks():
        return sum(map(int, Path(f"/proc/{app.pid}/stat").read_text().split()[13:15]))

    idle = ticks()
    time.sleep(1)
    assert ticks() == idle
    key = subprocess.Popen(["wtype", "-s", "200", "-P", "space", "-s", "500", "-p", "space"])
    time.sleep(0.45)
    pointer.position(140, 110)
    assert key.wait(timeout=3) == 0
    pointer.event(2, 272, 0)
    assert app.wait(timeout=4) == 0
    assert json.load(app.stdout)["geometry"] == "140,110 200x150"
    print("Escape, right-click, SIGTERM, reverse drag, Space and zero idle CPU ticks passed")


def check_commands(pointer, reference):
    for args in (["shot", "--format", "png"], ["scroll", "--duration", "0.1", "--no-overlay"]):
        app = start(*args)
        pointer.drag()
        assert app.wait(timeout=4) == 0
        record = json.load(app.stdout)
        assert record["geometry"] == pointer.geometry
        assert Path(record["path"]).read_bytes() == reference
    print("shot and scroll pixel exact")


def check_outputs(pointer):
    width, height = pointer.desktop
    ctl("eval", f'hl.monitor({{output="second",mode="1280x720@60",position="{width}x0",scale={SCALE}}})')
    ctl("output", "create", "headless", "second")
    time.sleep(0.4)
    pointer.desktop = width * 2, height
    pointer.region = width - 120, 80, 240, 180
    pointer.capture({pointer.reference()})
    print("drag across two outputs pixel exact")
    ctl("dispatch", 'hl.dsp.dpms({action="disable",monitor="second"})')
    time.sleep(0.3)
    assert b"dpmsStatus: 0" in ctl("monitors")
    pointer.region = 80, 60, 240, 180
    pointer.capture({pointer.reference()})
    print("selection with the other output asleep pixel exact")
    ctl("output", "remove", "second")
    time.sleep(0.4)


def check_large(pointer):
    ctl("eval", f'hl.monitor({{output="WAYLAND-1",mode="2560x1440@60",position="0x0",scale={SCALE}}})')
    time.sleep(0.6)
    client = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    assert client.stdout.readline().startswith("READY 2560 1440 ")
    time.sleep(1)
    pointer.desktop = int(2560 / SCALE), int(1440 / SCALE)
    pointer.region = 80, 60, int(1920 / SCALE), int(1080 / SCALE)
    reference = pointer.reference()
    report("still 1920x1080", [pointer.capture({reference}, quick=i % 2 == 0) for i in range(20)], 150)
    client.communicate("QUIT\n", timeout=3)


def main():
    rot("recent", "clear")
    assert rot("config", "get", "select.tool") == "own"
    width, height = int(1280 / SCALE), int(720 / SCALE)
    pointer = Drag(width, height)
    client = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    assert client.stdout.readline().startswith("READY")
    time.sleep(0.25)
    assert ctl("eval", "hl.config({animations={enabled=true}})").strip() == b"ok"
    reference = pointer.reference()
    report("still 480x360", [pointer.capture({reference}, quick=i % 2 == 0) for i in range(60)], 80)
    check_motion(client, pointer)
    check_commands(pointer, reference)
    check_controls(pointer, reference)
    if SCALE <= 1.25:
        pointer.region = 160, 120, 480, 360
        pointer.capture({pointer.reference()}, box=True)
        print("boxes passed")
    check_outputs(pointer)
    client.stdin.write("QUIT\n")
    client.stdin.flush()
    client.wait(timeout=3)
    check_large(pointer)


if __name__ == "__main__":
    main()
