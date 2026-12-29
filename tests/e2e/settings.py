"""Drive the settings card of the shelf inside the isolated Hyprland harness."""

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

import shelf
from selector import Drag, SCALE, ctl
from shelf import clear, click, move, picture, pid, plain, shot, snip, until
from snip import TIMED, recent, rot

SKIN = sys.argv[1] if len(sys.argv) > 1 else "spines"
MODE = (int(1280 * SCALE), int(720 * SCALE))
CONFIG = Path(os.environ["ROTULUS_CONFIG"])


def scale():
    return float(re.search(rb"scale: ([\d.]+)", ctl("monitors"))[1])


def layer():
    """Logical position and size of the pile's surface."""
    match = re.search(r"xywh: (-?\d+) (-?\d+) (\d+) (\d+),.* namespace: rotulus-shelf,", ctl("layers").decode())
    return tuple(map(int, match.groups())) if match else None


def place(text):
    """Centre of a drawn label, in logical pixels of the output."""
    for line in Path("places").read_text().splitlines():
        x, y, w, h, label = line.split(" ", 4)
        if label == text:
            left, top, _, _ = layer()
            size = scale()
            return left + (float(x) + min(float(w), 40 * size) / 2) / size, top + (float(y) + float(h) / 2) / size
    return None


def still(text):
    """Its place, once the card stopped moving."""
    before = place(text)
    time.sleep(0.12)
    return before if place(text) == before else None


def press(p, text, dx=0, dy=0):
    x, y = until(lambda: still(text), f"no control {text}")
    click(p, int(x + dx), int(y + dy))


def get(key):
    return rot("config", "get", key)


def saved(key, value):
    until(lambda: get(key) == value, f"{key} is {get(key)}, expected {value}")


def open_pile(p, width, height, corner="bottom-right"):
    until(pid, "pile")
    time.sleep(0.4)
    x = 100 if "left" in corner else width - 100
    y = 80 if "top" in corner else height - 80
    move(p, 5, height // 2)
    move(p, x, y)
    time.sleep(0.4)


def open_card(p, width, height, skin):
    beside = {"spines": (240, 79), "one-bit": (43, 137), "roll": (276, 29), "liquid-glass": (225, 123), "water": (254, 129)}
    x, y = beside[skin]
    click(p, width - x, height - y)
    until(lambda: place("Settings"), "card did not open")
    time.sleep(0.2)


def output(width, height, scale):
    ctl("eval", f'hl.monitor({{output="WAYLAND-1",mode="{width}x{height}@60",position="0x0",scale={scale}}})')
    time.sleep(0.6)
    return int(width / scale), int(height / scale)


def start(p):
    """Where a heading starts and the middle of its line."""
    x, y = until(lambda: place(p), f"no heading {p}")
    return x - 20, y


def grab(p, points):
    """Drag through POINTS and report the settings file before the release."""
    move(p, *points[0])
    p.event(2, 272, 1)
    for point in points[1:]:
        move(p, *point)
    before = get("shelf.colour")
    p.event(2, 272, 0)
    time.sleep(0.2)
    return before


def pictures():
    for i, height in enumerate([240, 200, 500, 240]):
        snip(f"{40+i*140},60 320x{height}")


def appearance(p, w, h, corner):
    """Pixels of the pile at rest and open. The drag tip has to be off, so time does not matter."""
    move(p, w // 2, 5)
    time.sleep(0.6)
    rest = shelf.pixels_in(f"0,0 {w}x{h}")
    open_pile(p, w, h, corner)
    return rest, shelf.pixels_in(f"0,0 {w}x{h}")


def check_choices(p, w, h):
    rot("config", "set", "shelf.skin", SKIN)
    pictures()
    open_pile(p, w, h)
    shot("open")
    open_card(p, w, h, SKIN)
    shot("card")
    looks = [("One bit", "one-bit"), ("Roll", "roll"), ("Liquid glass", "liquid-glass"), ("Water", "water")]
    for name, value in looks + [("Spines", "spines")]:
        press(p, name, dy=-28)
        saved("shelf.skin", value)
        time.sleep(0.3)
        assert (place("Colour") is not None) == (value == "spines")
        shot("card-" + value)
    x, y = start("Colour")
    points = [(int(x + 300), int(y + 70)), (int(x + 250), int(y + 60)), (int(x + 280), int(y + 55))]
    assert grab(p, points) == "auto"
    field = until(lambda: get("shelf.colour") != "auto" and get("shelf.colour"), "field not saved")
    hue = [(int(x + 150), int(y + 144)), (int(x + 20), int(y + 144)), (int(x + 10), int(y + 200))]
    assert grab(p, hue) == field
    until(lambda: get("shelf.colour") != field, "hue not saved")
    shot("picker")
    colour = get("shelf.colour")
    assert int(colour[1:3], 16) > 180 and int(colour[5:7], 16) < 100, colour
    press(p, "From each picture")
    saved("shelf.colour", "auto")
    press(p, "One colour")
    saved("shelf.colour", colour)
    for name in ["Small", "Large", "Medium"]:
        x, y = until(lambda: place(name), name)
        move(p, int(x), int(y))
        fixed = place("Settings")
        press(p, name)
        assert place("Settings") == fixed, "the card moved away from the pointer"
        saved("shelf.size", name.lower())
        time.sleep(0.2)
        move(p, w // 2, 5)
        time.sleep(0.4)
        assert place("Settings"), "the card left with the pointer"
        shot("size-" + name.lower())
    press(p, "Hide")
    saved("shelf.hint", "false")
    for name, value in [("Picture", "image"), ("File path", "path"), ("Nothing", "none"), ("Automatic", "auto")]:
        press(p, name)
        saved("capture.copy", value)
    check_folder(p)
    corners = ["top-left", "top-right", "bottom-left", "bottom-right"]
    for i in [0, 1, 2]:
        x, y = start("Corner")
        click(p, int(x + 52 * i + 25), int(y + 26))
        saved("shelf.corner", corners[i])
        time.sleep(0.2)
        left, top, width, height = layer()
        assert (left == 0) == (i % 2 == 0) and (place("4")[1] < h / 2) == (i < 2), layer()
        shot("corner-" + corners[i])
    press(p, "Small")
    saved("shelf.size", "small")
    last = dict(looks[2:] if SKIN in ("liquid-glass", "water") else looks[:1])
    name = next(name for name in last if last[name] == SKIN or len(last) == 1)
    press(p, name, dy=-28)
    saved("shelf.skin", last[name])
    press(p, "Back")
    until(lambda: not place("Settings"), "Back")
    look = lambda: appearance(p, w, h, "bottom-left")
    kept = until(lambda: (first := look()) == look() and first, "the pile does not come to rest")
    rot("shelf", "--hide")
    os.kill(pid(), 15)
    until(lambda: not pid(), "old shelf")
    shelf_process = subprocess.Popen(["./rotulus", "shelf"])
    until(pid, "fresh shelf")
    time.sleep(0.6)
    until(lambda: look() == kept, "a fresh pile looks different")
    clear()
    assert shelf_process.wait(timeout=3) == 0
    print(f"scale {SCALE} every setting chosen, shown and saved, and a fresh pile looks the same")


def check_folder(p):
    home = os.environ["HOME"]
    press(p, "In Screenshots")
    saved("output.directory", home + "/Pictures/Screenshots")
    until(lambda: place("Every scroll is kept for good. Folder:"), "no warning")
    until(lambda: place("~/Pictures/Screenshots"), "no path")
    tool = Path("bin/zenity")
    tool.parent.mkdir(exist_ok=True)
    chosen = home + "/My pictures/of scrolls"
    for script, value, note in [
        ("exit 1", home + "/Pictures/Screenshots", "~/Pictures/Screenshots"),
        (f"sleep 1; printf '%s' '{chosen}'", chosen, "~/My pictures/of scrolls"),
        ("exit 7", chosen, "Could not open a window to choose a folder."),
    ]:
        tool.write_text("#!/bin/sh\n" + script + "\n")
        tool.chmod(0o755)
        press(p, "Other folder")
        if "sleep" in script:
            until(lambda: place("Choose a folder in the window that opened."), "waiting for a folder")
        until(lambda: place(note), note)
        saved("output.directory", value)
    shot("folder")
    press(p, "24 hours only")
    saved("output.directory", "")


def check_capture(p, w, h):
    rot("config", "set", "shelf.skin", SKIN)
    region = f"{w-700},0 420x{h}"
    clean = Path(snip(region)["path"]).read_bytes()
    clear()
    pictures()
    open_pile(p, w, h)
    open_card(p, w, h, SKIN)
    x, y = start("Back")
    left, top = int(x - 26), int(y - 23)
    reach = {"spines": 0, "one-bit": 4}.get(SKIN, 9)
    beside = [f"{left+40},{top+30} 60x60", f"{left+120},{top+200} 9x7", f"{left+300},{top-reach-20} 30x{21+reach}"]
    if reach:
        beside.append(f"{left+344},{top+100} 20x40")
    shot("before-capture")
    # A new picture arranges the pile again beneath a resting pointer, and still opens nothing.
    move(p, w - 112, h - 200)
    snip("40,40 50x50")
    time.sleep(0.6)
    assert "Copy picture" not in Path("labels").read_text().splitlines()
    seen = [plain(r) for r in beside]
    assert picture(region) == clean, ("the card reached the picture", Path("wait").read_text())
    until(lambda: place("Settings"), "card after a capture")
    press(p, "Large")
    saved("shelf.size", "large")
    assert picture(region) == clean, "the large pile reached the picture"
    press(p, "Medium")
    saved("shelf.size", "medium")
    lock = subprocess.Popen(["flock", CONFIG.parent, "cat"], stdin=subprocess.PIPE)
    time.sleep(0.2)
    press(p, "Hide")
    press(p, "Small")
    assert get("shelf.hint") == "true" and get("shelf.size") == "medium"
    began = time.monotonic()
    assert picture(region) == clean, "capture during a save"
    waited = int(Path("wait").read_text()) / 1e6
    assert waited < 140 or not TIMED, waited
    shot("saving")
    lock.communicate()
    saved("shelf.hint", "false")
    saved("shelf.size", "small")
    print(f"capture during a blocked save exact, waited {waited:.1f} ms")
    CONFIG.parent.chmod(0o500)
    try:
        press(p, "Large")
        until(lambda: place("Size not saved. The old one is back."), "failure not shown")
        time.sleep(0.2)
        shot("failure")
        assert get("shelf.size") == "small"
    finally:
        CONFIG.parent.chmod(0o700)
    press(p, "Medium")
    until(lambda: place("Settings"), "failure stays")
    saved("shelf.size", "medium")
    time.sleep(1)
    shelf.check_idle()
    # Changes that wait for a running save outlive the pile.
    lock = subprocess.Popen(["flock", CONFIG.parent, "cat"], stdin=subprocess.PIPE)
    time.sleep(0.2)
    press(p, "Large")
    press(p, "Show")
    rot("recent", "clear")
    until(lambda: not layer(), "shelf did not leave")
    lock.communicate()
    saved("shelf.hint", "true")
    saved("shelf.size", "large")
    rot("config", "set", "shelf.size", "medium")
    until(lambda: not pid(), "old shelf")
    for r, before in zip(beside, seen):
        assert plain(r) == before, r
    print(f"{SKIN} scale {SCALE}: captures across, beside and under the card exact, failures shown")


def check_small(p, w, h):
    w, h = output(1280, 720, 2)
    p.desktop = w, h
    rot("config", "set", "shelf.skin", SKIN)
    for i in range(4):
        snip(f"{40+i*100},40 200x120")
    open_pile(p, w, h)
    open_card(p, w, h, SKIN)
    shot("small-top")
    x, y = until(lambda: place("Settings"), "small card")
    move(p, int(x), int(y + 80))
    for _ in range(30):
        p.event(3, 0, 15 << 8)
        time.sleep(0.02)
    time.sleep(0.3)
    shot("small-bottom")
    press(p, "In Screenshots")
    saved("output.directory", os.environ["HOME"] + "/Pictures/Screenshots")
    for name in ("Back", "Medium", "In Screenshots"):
        x, y = place(name)
        left, top, width, height = layer()
        if name != "Medium":
            assert left <= x < left + width and top <= y < top + height, name
    clear()
    print(f"{SKIN}: every row of the card is reached on {w}x{h}")


def check_reader(p, w, h):
    os.environ["XDG_AI_HOME"] = "/run/nested/ai"
    directory = Path("/run/nested/ai/providers")
    directory.mkdir(parents=True, exist_ok=True)
    program = Path("/run/nested/local")
    shutil.copyfile("tests/text_fake.py", program)
    program.chmod(0o700)
    offer = dict(method="text-recognition/1", variant="book", network="none", billing="free", inputs=["image/png"])
    offer |= dict(languages=["zh"], features=[], download_bytes=38962707, license="MIT")
    manifest = dict(schema="provider/1", id="local", name="Local", argv=[str(program)], offers=[offer])
    (directory / "local.json").write_text(json.dumps(manifest))
    os.environ.update(TEXT_DELAY="1", TEXT_LARGE="1")
    pictures()
    open_pile(p, w, h)
    time.sleep(0.6)
    open_card(p, w, h, SKIN)
    until(lambda: place("Licence: MIT"), "offer")
    shot("reader-offer")
    press(p, "Install")
    until(lambda: place("12 of 39 MB"), "progress")
    shot("reader-progress")
    until(lambda: place("Installed. Copy text is now on every picture."), "installed", 8)
    shot("reader-installed")
    calls = (Path.home() / "calls").read_text()
    assert calls.count("enable") == 1 and "serve" not in calls, calls
    clear()
    print("text reader installed from the card without reading a picture")


def main():
    os.environ["CHECK_LABELS"] = "1"
    part = sys.argv[2] if len(sys.argv) > 2 else "choices"
    client = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    assert client.stdout.readline().startswith(b"READY")
    w, h = output(*MODE, SCALE)
    p = Drag(w, h)
    dict(choices=check_choices, capture=check_capture, small=check_small, reader=check_reader)[part](p, w, h)
    client.kill()


if __name__ == "__main__":
    main()
