"""Exercise the built-in selector on synthetic nested outputs only."""

import json
import math
import os
from pathlib import Path
import re
import subprocess
import threading
import time

from snip import TIMED, Pointer, recent, rot, select_snip, wait_for_selector
from verify import decode_png_rgba

SCALE = float(os.environ["NESTED_SCALE"])
NAMESPACE = b"rotulus-select"


def ctl(*args):
    """Asks again when a busy compositor does not answer. Commands are given once."""
    for _ in range(0 if args[0] in ("eval", "dispatch", "output") else 10):
        done = subprocess.run(["hyprctl", *args], stdout=subprocess.PIPE)
        if done.returncode == 0:
            return done.stdout
        time.sleep(0.5)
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
    assert p95 < limit or not TIMED, times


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


def start(*args, **kwargs):
    app = subprocess.Popen(["./rotulus", *args, "--json"], stdout=subprocess.PIPE, **kwargs)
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


def read_frames(log, begin):
    """Return the output of each layer surface and its commits after BEGIN: (outran its callback, pixels sent)."""
    outputs, parents, callbacks = {}, {}, {}
    damage, pending, frames = {}, set(), {}
    for number, line in enumerate(log):
        if m := re.search(r"get_layer_surface\(.*?wl_surface[#@](\d+), wl_output[#@](\d+)", line):
            outputs[m[1]] = m[2]
            frames[m[1]] = []
        elif m := re.search(r"get_subsurface\(.*?wl_surface[#@](\d+), wl_surface[#@](\d+)\)", line):
            parents[m[1]] = m[2]
        elif m := re.search(r"wl_callback[#@](\d+)\.done\(", line):
            pending.discard(callbacks.pop(m[1], None))
        elif m := re.search(r"-> wl_surface[#@](\d+)\.(\w+)\((.*)\)", line):
            surface, request, values = m.groups()
            top = parents.get(surface, surface)
            if request == "frame":
                callbacks[re.search(r"wl_callback[#@](\d+)", values)[1]] = top
            elif request in ("damage", "damage_buffer"):
                w, h = map(int, values.split(", ")[2:])
                damage[top] = damage.get(top, 0) + w * h
            elif request == "commit" and top == surface and surface in frames:
                if number >= begin:
                    frames[surface].append((surface in pending, damage.get(surface, 0)))
                damage[surface] = 0
                pending.add(surface)
    return outputs, frames


def check_cost(pointer):
    """A fast drag on the first of two outputs, judged by what the selector asks of the compositor."""
    log = Path("wayland.log")
    pointer.position(80, 60)
    with log.open("w") as stderr:
        app = start("snip", "--copy", "none", stderr=stderr, env=dict(os.environ, WAYLAND_DEBUG="client"))
    time.sleep(0.2)
    before = log.read_text().count("get_registry")
    pointer.event(2, 272, 1)
    time.sleep(0.2)
    begin = len(log.read_text().splitlines())
    assert log.read_text().count("get_registry") == before + 1, "the press opened no capture connection"
    moves = 400
    for i in range(moves):
        pointer.position(120 + i, 100 + i)
        time.sleep(0.002)
    time.sleep(0.2)
    lines = log.read_text().splitlines()
    pointer.event(2, 273, 1)
    pointer.event(2, 273, 0)
    assert app.wait(timeout=4) == 130
    outputs, frames = read_frames(lines, begin)
    assert len(set(outputs.values())) == 2, outputs
    drawn = [f for f in frames.values() if f]
    assert len(drawn) == 1, ("an untouched output was redrawn", {k: len(f) for k, f in frames.items()})
    children = re.findall(r"get_subsurface\(.*?, wl_surface[#@](\d+)\)", "".join(lines))
    assert sorted(map(children.count, set(children))) == [4, 5], "an output without the pointer paid for a label"
    seen = sum("wl_pointer" in line and ".motion(" in line for line in lines[begin:])
    assert seen >= moves and 10 <= len(drawn[0]) < moves, (seen, len(drawn[0]))
    assert not any(early for early, _ in drawn[0]), "a commit did not wait for its frame"
    largest = max(area for _, area in drawn[0])
    assert 0 < largest <= 1280 * 720 // 50, ("one move damaged a large area", largest)
    print(f"{moves} moves made {len(drawn[0])} commits of at most {largest} pixels, the other output none")


def check_dim(pointer):
    """The region keeps its pixels and the strips around it meet without a gap or an overlap."""
    around = "40,20 80x80"
    shot = lambda: decode_png_rgba(Path(rot("snip", "--geometry", around, "--copy", "none")))
    w, h, plain = shot()
    ctl("eval", "hl.config({animations={enabled=false}})")
    app = start("snip", "--copy", "none")
    pointer.position(80, 60)
    time.sleep(0.05)
    pointer.event(2, 272, 1)
    pointer.position(399, 299)
    time.sleep(0.2)
    _, _, dimmed = shot()
    pointer.event(2, 273, 1)
    pointer.event(2, 273, 0)
    assert app.wait(timeout=4) == 130
    ctl("eval", "hl.config({animations={enabled=true}})")
    for i, (a, b) in enumerate(zip(plain, dimmed)):
        x, y = i // 4 % w, i // 4 // w
        inside = i % 4 == 3 or (x >= 40 * SCALE and y >= 40 * SCALE)
        assert abs(b - (a if inside else a * (1 - 0x68 / 255))) <= 1, (x, y, a, b)
    print("dimmed around the region without a seam")


def check_layout(pointer):
    """What a drag marks stays in its place on an output that moves, changes its scale or turns."""
    before = width, height = pointer.desktop
    # A layer that glides after its output has the pointer elsewhere until it arrives.
    ctl("eval", "hl.config({animations={enabled=false}})")

    def monitor(scale=SCALE, transform=0, position="0x0"):
        rule = f'mode="1280x720@60",position="{position}",scale={scale},transform={transform}'
        assert ctl("eval", f'hl.monitor({{output="WAYLAND-1",{rule}}})').strip() == b"ok"
        time.sleep(0.35)

    for name, change, desktop, begin, end, corner in (
        ("moved", dict(position="100x0"), before, (120, 90), (299, 199), (220, 90)),
        ("rescaled", dict(scale=2), (640, 360), (120, 90), (299, 199), (120, 90)),
        ("turned", dict(transform=1), (height, width), (120, 90), (299, 199), (120, 90)),
        ("shrunk", dict(scale=2), (640, 360), (width - 50, 90), (499, 199), (639, 90)),
    ):
        for args in (["snip", "--copy", "none"], ["shot", "--format", "png"]):
            app = start(*args)
            pointer.desktop = before
            pointer.position(*begin)
            time.sleep(0.05)
            pointer.event(2, 272, 1)
            time.sleep(0.1)
            pointer.position(begin[0] + 30, begin[1] + 30)
            time.sleep(0.1)
            monitor(**change)
            pointer.desktop = desktop
            pointer.position(*end)
            time.sleep(0.1)
            tip = [int(v) for v in ctl("cursorpos").split(b",")]
            assert tip != [begin[0] + 30, begin[1] + 30]
            (x, right), (y, bottom) = (sorted(ends) for ends in zip(corner, tip))
            expected = f"{x},{y} {right - x + 1}x{bottom - y + 1}"
            pointer.event(2, 272, 0)
            out, _ = app.communicate(timeout=5)
            assert app.returncode == 0, (name, args, app.returncode)
            item = json.loads(out)
            assert item["geometry"] == expected, (name, args, item["geometry"], expected)
            fresh = Path(rot("snip", "--geometry", expected, "--copy", "none"))
            assert Path(item["path"]).read_bytes() == fresh.read_bytes(), (name, args)
            monitor()
            pointer.desktop = before
    ctl("eval", "hl.config({animations={enabled=true}})")
    print("output moved, rescaled, turned and shrunk under a drag pixel exact")


def check_outputs(pointer):
    width, height = pointer.desktop
    ctl("eval", f'hl.monitor({{output="second",mode="1280x720@60",position="{width}x0",scale={SCALE}}})')
    ctl("output", "create", "headless", "second")
    time.sleep(0.4)
    pointer.desktop = width * 2, height
    pointer.region = width - 120, 80, 240, 180
    reference = pointer.reference()
    for i in range(6):
        pointer.capture({reference}, quick=i % 2 == 0)
    print("drag across two outputs pixel exact")
    check_cost(pointer)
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
    check_dim(pointer)
    check_controls(pointer, reference)
    check_layout(pointer)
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
