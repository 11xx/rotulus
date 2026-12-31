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


def place(text, last=False):
    """Centre of a drawn label, in logical pixels of the output. Of equal ones, the first or the LAST."""
    for line in Path("places").read_text().splitlines()[:: -1 if last else 1]:
        x, y, w, h, label = line.split(" ", 4)
        if label == text:
            left, top, _, _ = layer()
            size = scale()
            return left + (float(x) + min(float(w), 40 * size) / 2) / size, top + (float(y) + float(h) / 2) / size
    return None


def still(text, last=False):
    """Its place, once the card stopped moving."""
    before = place(text, last)
    time.sleep(0.12)
    return before if place(text, last) == before else None


def press(p, text, dx=0, dy=0, last=False):
    x, y = until(lambda: still(text, last), f"no control {text}")
    click(p, int(x + dx), int(y + dy))


def get(key):
    return rot("config", "get", key)


def tab(p, name):
    press(p, name)
    time.sleep(0.2)


def align(p, heading, i):
    """Press one of the six buttons beneath the map: left, centre, right, top, middle, bottom."""
    x, y = start(heading)
    down = 211 if heading == "Where the pile stands" else 251
    click(p, int(x + 52 * i + 25), int(y + down))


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
    beside = {"spines": (240, 109), "pills": (198, 104), "one-bit": (216, 109), "roll": (276, 29), "liquid-glass": (210, 93), "water": (215, 102)}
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
    looks = [("Pills", "pills"), ("One bit", "one-bit"), ("Roll", "roll"), ("Liquid glass", "liquid-glass"), ("Water", "water")]
    for name, value in looks + [("Spines", "spines")]:
        press(p, name)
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
    press(p, "Off")
    saved("interface.motion", "false")
    time.sleep(0.2)
    drawn = Path("drawn")
    drawn.write_text("")
    move(p, *map(int, place("Large")))
    move(p, *map(int, place("Small")))
    frames = drawn.read_text().splitlines()
    assert 0 < len(frames) <= 4, frames
    press(p, "On")
    saved("interface.motion", "true")
    tab(p, "Capture")
    for name, value in [("Picture", "image"), ("File path", "path"), ("Nothing", "none"), ("Automatic", "auto")]:
        press(p, name)
        saved("capture.copy", value)
    for name, value in [("Leave out", "exclude"), ("Keep", "include")]:
        press(p, name)
        saved("capture.layers", value)
    check_folder(p)
    check_scroll_tab(p, w, h)
    check_place(p, w, h)
    tab(p, "Look")
    press(p, "Small")
    saved("shelf.size", "small")
    last = dict(looks[3:] if SKIN in ("liquid-glass", "water") else looks[:1])
    name = next(name for name in last if last[name] == SKIN or len(last) == 1)
    press(p, name)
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


def middle():
    """The number on the pile, which stands with it."""
    return until(lambda: still("4"), "the pile does not come to rest")


def check_place(p, w, h):
    tab(p, "Place")
    shot("place")
    title = "Where the pile stands"
    seen = {}
    for i, value in [(0, "bottom-left"), (3, "top-left"), (2, "top-right"), (4, "100.0% 50.0%"), (1, "50.0% 50.0%")]:
        align(p, title, i)
        saved("shelf.place", value)
        assert get("shelf.corner") == value
        time.sleep(0.4)
        seen[value] = middle()
        shot("place-" + value.replace("% ", "x").replace("%", ""))
    assert seen["bottom-left"][0] < w / 4 and seen["bottom-left"][1] > h * 3 / 4, seen
    assert seen["top-right"][0] > w * 3 / 4 and seen["top-right"][1] < h / 4, seen
    assert abs(seen["100.0% 50.0%"][1] - h / 2) < 70 and abs(seen["50.0% 50.0%"][0] - w / 2) < 90, seen
    # On the map, with the middle of the height as a stop, and nothing written before the release.
    x, y = start(title)
    before = get("shelf.place")
    move(p, int(x + 156), int(y + 103))
    p.event(2, 272, 1)
    for dx in (20, 60, 78):
        move(p, int(x + 156 + dx), int(y + 104))
    shot("place-dragging")
    assert get("shelf.place") == before
    p.event(2, 272, 0)
    until(lambda: get("shelf.place") != before, "the place was not saved")
    across, down = (float(share.strip("%")) for share in get("shelf.place").split())
    assert 74 < across < 84 and down == 50, (across, down)
    # The pile itself, which moves with the pointer.
    time.sleep(0.4)
    x, y = middle()
    aim = w * 0.3, h * 0.75
    move(p, int(x), int(y))
    p.event(2, 272, 1)
    for share in (0.2, 0.6, 1):
        move(p, int(x + (aim[0] - x) * share), int(y + (aim[1] - y) * share))
    shot("place-carried")
    p.event(2, 272, 0)
    until(lambda: get("shelf.place") != f"{across}% {down}%", "the pile was not carried")
    time.sleep(0.4)
    at = middle()
    # In the other half of the screen the pile is the other way round, and the number on its other side.
    assert abs(at[0] - aim[0]) < 130 and abs(at[1] - aim[1]) < 60, (at, aim)
    kept = get("shelf.place")
    move(p, 5, 5)
    press(p, "Back")
    until(lambda: not place("Settings"), "Back")
    move(p, 6, 6)
    time.sleep(1.2)  # until the pile has folded
    left, top, width, height = layer()
    assert width < 400 and left <= at[0] < left + width and top <= at[1] < top + height, (layer(), at)
    now = middle()
    assert abs(now[0] - at[0]) < 2 and abs(now[1] - at[1]) < 2, "the pile moved as its settings closed"
    # It opens where it stands, and brings the card back on the same tab.
    move(p, int(at[0]), int(at[1]))
    time.sleep(0.4)
    shot("place-opened")
    rot("settings")
    until(lambda: place(title), "the card forgot its tab")
    assert get("shelf.place") == kept
    align(p, title, 0)
    align(p, title, 5)
    saved("shelf.place", "bottom-left")


def check_scroll_tab(p, w, h):
    tab(p, "Scroll")
    for name, value in [("Thick", "8"), ("Thin", "2"), ("Medium", "4")]:
        press(p, name)
        saved("overlay.width", value)
    press(p, "Hide")
    saved("overlay.enabled", "false")
    press(p, "Show")
    saved("overlay.enabled", "true")
    x, y = start("Colour of the border")
    click(p, int(x + 52 * 2 + 25), int(y + 25))
    saved("overlay.color", "#3E8FB0FF")
    shot("scroll-tab")
    press(p, "Fixed place")
    saved("scroll.button", "50.0% 100.0%")
    time.sleep(0.3)
    shot("scroll-fixed")
    align(p, "Scroll and Stop button", 3)
    saved("scroll.button", "50.0% 0.0%")
    press(p, "Beside the box")
    saved("scroll.button", "box")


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


def same(got, clean, what):
    if got != clean:
        Path("clean.png").write_bytes(clean)
        Path("got.png").write_bytes(got)
        raise AssertionError((what, Path("wait").read_text()))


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
    same(picture(region), clean, "the card reached the picture")
    until(lambda: place("Settings"), "card after a capture")
    press(p, "Large")
    saved("shelf.size", "large")
    same(picture(region), clean, "the large pile reached the picture")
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
    tab(p, "Text")
    move(p, int(x), int(y + 100))
    for _ in range(30):
        p.event(3, 0, 15 << 8)
        time.sleep(0.02)
    time.sleep(0.3)
    shot("small-bottom")
    press(p, "Arabic")
    saved("text.languages", "ar")
    for name in ("Back", "Arabic"):
        x, y = place(name)
        left, top, width, height = layer()
        assert left <= x < left + width and top <= y < top + height, name
    clear()
    print(f"{SKIN}: every row of the card is reached on {w}x{h}")


def down(p):
    """Scroll the card to its end."""
    tab(p, "Text")
    x, y = until(lambda: place("Settings"), "no card")
    move(p, int(x), int(y + 120))
    for _ in range(40):
        p.event(3, 0, 15 << 8)
        time.sleep(0.02)
    time.sleep(0.3)


def opened(what):
    began = time.monotonic()
    rot("settings")
    print(f"settings {what} after {1000 * (time.monotonic() - began):.0f} ms")
    assert layer() and place("Settings"), "the command returned before the card was there"


def check_alone(p, w, h):
    rot("config", "set", "shelf.skin", SKIN)
    opened("opened without a picture")
    first = pid()
    time.sleep(0.3)
    shot("alone")
    assert place("Close") and not place("Back")
    opened("found the open card")
    assert pid() == first
    press(p, "Small")
    saved("shelf.size", "small")
    press(p, "Medium")
    saved("shelf.size", "medium")
    time.sleep(1)
    shelf.check_idle()
    region = f"{w-500},0 500x{h}"
    press(p, "Close")
    until(lambda: not pid(), "the card stayed")
    time.sleep(0.4)
    clean = plain(region)
    # Pictures from before do not bring the pile along, and a new one does.
    snip("40,60 320x240")
    until(pid, "pile")
    os.kill(pid(), 15)
    until(lambda: not pid(), "old shelf")
    opened("opened beside older pictures")
    time.sleep(0.3)
    assert "Copy picture" not in Path("labels").read_text().splitlines()
    same(plain(region), clean, "the card alone reached a picture")
    assert place("Close")
    snip("400,60 320x240")
    until(lambda: place("Back"), "the pile did not come with the new picture")
    shot("joined")
    press(p, "Back")
    until(lambda: not place("Settings"), "Back")
    assert pid(), "the pile left with the card"
    move(p, 5, h // 2)
    opened("opened in the pile at rest")
    assert place("Back")
    clear()
    second = lambda: b"rotulus-shelf," in ctl("layers").partition(b"Monitor second:")[2].split(b"Monitor ")[0]
    ctl("eval", f'hl.monitor({{output="second",mode="1280x720@60",position="{w}x0",scale=1}})')
    ctl("output", "create", "headless", "second")
    time.sleep(0.6)
    for name in ["second", "WAYLAND-1"]:
        ctl("dispatch", f'hl.dsp.focus({{monitor="{name}"}})')
        time.sleep(0.2)
        opened("opened on " + name)
        assert second() == (name == "second"), "the card is not on the screen in use"
        os.kill(pid(), 15)
        until(lambda: not pid(), "the card stayed")
    ctl("output", "remove", "second")
    broken = subprocess.run(["./rotulus", "settings"], env=dict(os.environ, WAYLAND_DISPLAY="none"), stderr=subprocess.PIPE)
    assert broken.returncode == 2 and b"cannot show the settings" in broken.stderr, broken
    print(f"{SKIN} scale {SCALE}: the card opens alone, in the pile and with a clear refusal")


def check_reader(p, w, h):
    os.environ["XDG_AI_HOME"] = "/run/nested/ai"
    directory = Path("/run/nested/ai/providers")
    directory.mkdir(parents=True, exist_ok=True)
    program = Path("/run/nested/local")
    shutil.copyfile("tests/text_fake.py", program)
    program.chmod(0o700)
    offer = dict(method="text-recognition/1", variant="book", network="none", billing="free", inputs=["image/png"])
    offer |= dict(languages=["en", "zh"], features=[], download_bytes=38962707, license="MIT")
    manifest = dict(schema="provider/1", id="local", name="Local", argv=[str(program)], offers=[offer])
    other = dict(offer, variant="plain", languages=["en"], download_bytes=0)
    (directory / "other.json").write_text(json.dumps(dict(manifest, id="other", name="Other", offers=[other])))
    (directory / "local.json").write_text(json.dumps(manifest))
    os.environ.update(TEXT_DELAY="1", TEXT_LARGE="1")
    pictures()
    open_pile(p, w, h)
    time.sleep(0.6)
    open_card(p, w, h, SKIN)
    down(p)
    press(p, "Local")
    saved("text.provider", "local/book")
    until(lambda: place("Licence: MIT"), "offer")
    shot("reader-offer")
    press(p, "Install")
    until(lambda: place("12 of 39 MB"), "progress")
    shot("reader-progress")
    until(lambda: place("Ready, with Local."), "installed", 8)
    until(lambda: not place("39 MB"), "the list still offers the download")
    shot("reader-installed")
    calls = (Path.home() / "calls").read_text()
    assert calls.count("enable") == 1 and "serve" not in calls, calls
    press(p, "Choose for me")
    saved("text.provider", "")
    # A choice made elsewhere arrives when the card is asked for again, and a tag without a button stays.
    rot("config", "set", "text.languages", "zh-Hant")
    rot("settings")
    until(lambda: place("Also in the file: zh-Hant"), "other tag")
    press(p, "English")
    saved("text.languages", "zh-Hant,en")
    rot("config", "set", "text.languages", "")
    rot("settings")
    until(lambda: place("None chosen: the system language and English."), "no languages")
    print("text reader installed from the card without reading a picture")
    for name, value, reader in [
        ("English", "en", "Installed"),
        ("Chinese", "en,zh", "Installed, not Chinese"),
        ("English", "zh", None),
        ("Greek", "zh,el", None),
    ]:
        press(p, name)
        saved("text.languages", value)
        time.sleep(0.6)
        down(p)  # A longer list goes on below the edge of the card.
        until(lambda: place("Local"), "no reader")
        until(lambda: bool(place("Other")) == bool(reader), "the readers do not follow the languages")
        assert not reader or place(reader), reader
    until(lambda: place("It does not know Greek."), "no word of what is left out")
    shot("reader-partly")
    press(p, "Chinese")
    saved("text.languages", "el")
    until(lambda: place("No text reader knows these languages."), "no warning")
    shot("reader-none")
    press(p, "Chinese")
    press(p, "Greek")
    saved("text.languages", "zh")
    until(lambda: place("Ready, with Local."), "ready again")
    clear()
    print("languages chosen in order, and only the readers that know them are offered")
    check_closed_early(p)


def check_closed_early(p):
    """A download goes on when the card is closed, and can be watched again."""
    book = Path.home() / "book"
    until(lambda: not pid(), "old shelf")
    book.unlink()
    os.environ["TEXT_DELAY"] = "8"
    calls = (Path.home() / "calls").read_text().count("enable")
    rot("config", "set", "text.provider", "local/book")
    opened("opened to install")
    down(p)
    press(p, "Install")
    until(lambda: place("12 of 39 MB"), "progress")
    worker = pid()

    def lives():
        stat = Path(f"/proc/{worker}/stat")
        return stat.exists() and ") Z " not in stat.read_text()

    press(p, "Close")
    until(lambda: not layer(), "the card stayed")
    assert lives() and not book.exists()
    opened("opened during the download")
    assert pid() == worker
    down(p)
    until(lambda: place("12 of 39 MB"), "the progress is not there again", 2)
    press(p, "Close")
    until(lambda: not layer(), "the card stayed again")
    until(lambda: not lives(), "the shelf outlived the download", 8)
    assert book.exists() and (Path.home() / "calls").read_text().count("enable") == calls + 1
    print("a download outlives the card")


def register(ident, name, body, **more):
    """A program that adds a button. It gets the picture as its last argument."""
    folder = Path(os.environ["XDG_DATA_HOME"]) / "rotulus/actions"
    folder.mkdir(parents=True, exist_ok=True)
    program = folder / ident
    program.write_text("#!/bin/sh\n" + body)
    program.chmod(0o700)
    manifest = dict(schema="rotulus/action-1", id=ident, name=name, program="example", argv=[str(program)]) | more
    (folder / f"{ident}.json").write_text(json.dumps(manifest))


def labels():
    return Path("labels").read_text().splitlines()


def point(p, w, h, text):
    """Rest on a button of the newest picture. Spines show the words only of the stripe under the pointer."""
    move(p, w - 100, h - shelf.HANDLE)
    time.sleep(0.4)
    move(p, w - 112, h - shelf.ROW)
    time.sleep(0.3)
    if SKIN != "spines":
        move(p, *map(int, until(lambda: still(text), f"no button {text}")))
        return
    for x in range(w - 202, w - 500, -50):
        move(p, x, h - shelf.ROW)
        time.sleep(0.2)
        if text in labels():
            return
    raise AssertionError(f"no stripe {text}")


def press_here(p):
    p.event(2, 272, 1)
    time.sleep(0.07)
    p.event(2, 272, 0)


def check_programs(p, w, h):
    rot("config", "set", "shelf.skin", SKIN)
    opened("opened without programs")
    tab(p, "Capture")
    assert not place("Buttons of other programs")
    press(p, "Close")
    until(lambda: not pid(), "the card stayed")
    register("reader", "Read aloud", f'cp "$1" {Path.cwd()}/given\n', icon="sound")
    opened("opened with a program")
    tab(p, "Capture")
    until(lambda: place("Buttons of other programs"), "the program is not listed")
    assert place("Read aloud") and place("example")
    shot("off")
    press(p, "On", last=True)
    saved("actions.enabled", "reader")
    time.sleep(0.3)
    shot("on")
    press(p, "Off", last=True)
    saved("actions.enabled", "")
    press(p, "Close")
    until(lambda: not pid(), "the card stayed")
    print(f"{SKIN} scale {SCALE}: a program is listed and turned on and off")

    register("other", "Send", "exit 1\n", icon="send")
    rot("config", "set", "actions.enabled", "reader,other")
    move(p, 50, 50)
    pictures()
    until(pid, "pile")
    newest = Path(recent()[0]["path"]).read_bytes()
    point(p, w, h, "Read aloud")
    shot("offered")
    given = Path("given")
    assert not given.exists()
    press_here(p)
    until(lambda: given.exists() and given.stat().st_size == len(newest), "the program did not get the picture")
    assert given.read_bytes() == newest and recent()[0]["keep_until"] > time.time() * 1000 + 280000
    time.sleep(0.3)
    assert "Did not work" not in labels()
    point(p, w, h, "Send")
    press_here(p)
    until(lambda: "Did not work" in labels(), "a failure is not shown")
    shot("failed")
    until(lambda: "Did not work" not in labels(), "the failure stayed")
    clear()
    print(f"{SKIN} scale {SCALE}: a program gets the picture, and a failure is shown")


def main():
    os.environ["CHECK_LABELS"] = "1"
    part = sys.argv[2] if len(sys.argv) > 2 else "choices"
    client = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    assert client.stdout.readline().startswith(b"READY")
    w, h = output(*MODE, SCALE)
    p = Drag(w, h)
    dict(choices=check_choices, capture=check_capture, small=check_small, reader=check_reader, alone=check_alone, programs=check_programs)[part](p, w, h)
    client.kill()


if __name__ == "__main__":
    main()
