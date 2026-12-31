"""Synthetic shelf captures and transfers inside the isolated Hyprland harness."""

import hashlib
import json
import os
from pathlib import Path
import re
import signal
import shutil
import subprocess
import sys
import time
from urllib.parse import unquote, urlparse

from selector import Drag, SCALE, ctl
from snip import TIMED, recent, rot
from verify import decode_png_rgba, expected_doc_row_rgba

SKIN = sys.argv[1] if len(sys.argv) > 1 else "spines"
SPINES = SKIN == "spines"
PILLS = SKIN == "pills"
ROLL = SKIN == "roll"
BITS = SKIN == "one-bit"
LIQUID = SKIN == "liquid-glass"
WATER = SKIN == "water"
GLASS = os.environ.get("GLASS") == "1"
PW, PH = (2560, 1440) if SCALE == 2 else (1280, 720)
W, H = int(PW / SCALE), int(PH / SCALE)
HANDLE = 32 if ROLL else 80
ROW = 121 if ROLL else 222 if BITS or PILLS else 200
GAP = 118
CLOSE = (248, 29) if ROLL else (198, 66) if PILLS else (216, 73) if BITS else (210, 55) if LIQUID else (215, 60) if WATER else (204, 79)
# From the edge of the screen: where the actions start, and how wide each is. The first is nearest to the picture.
START, *WIDTHS = {
    "spines": (177, 50, 50, 50, 50, 50),
    "pills": (209, 86, 122, 140, 80, 104),
    "one-bit": (202, 88, 126, 140, 80, 104),
    "roll": (209, 88, 126, 140, 82, 106),
    "liquid-glass": (204, 82, 116, 130, 76, 96),
    "water": (200, 96, 134, 148, 92, 114),
}[SKIN]
ACTIONS = ["scroll", "text", "copy", "save", "remove"]
CORNER = f"{W-320},{H-320} 320x320"
ELSEWHERE = "40,40 320x320"
SHOTS = Path(f"shots-{SCALE}")
SHOTS.mkdir(exist_ok=True)


def action(name, *missing):
    """How far the middle of an action is from the edge of the screen. MISSING ones are not on the picture."""
    before = [w for a, w in zip(ACTIONS, WIDTHS) if a not in missing and ACTIONS.index(a) < ACTIONS.index(name)]
    return START + sum(before) + WIDTHS[ACTIONS.index(name)] // 2


def until(test, what, seconds=10):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        result = test()
        if result:
            return result
        time.sleep(0.02)
    raise AssertionError(what)


def pid():
    match = re.search(rb"namespace: rotulus-shelf, pid: (\d+)", ctl("layers"))
    return int(match[1]) if match else None


def pixels_in(region):
    return subprocess.check_output(["grim", "-g", region, "-t", "ppm", "-"]).split(b"\n", 3)[3]


def badge(width=W, height=H):
    if ROLL:
        data = pixels_in(f"{width-73},{height-42} 22x18")
        return sum(r > 100 and g < 80 for r, g in zip(data[::3], data[1::3])) > 15
    if BITS:
        data = pixels_in(f"{width-165},{height-146} 128x16")
        return data[::3].count(0) > 24
    if LIQUID or PILLS:
        data = pixels_in(f"{width-(44 if PILLS else 40)},{height-(148 if PILLS else 132)} 24x24")
        return sum(b > 230 and r < 60 for r, b in zip(data[::3], data[2::3])) > 150
    if WATER:
        data = pixels_in(f"{width-78},{height-74} 28x28")
        return sum(min(p) > 250 for p in zip(data[::3], data[1::3], data[2::3])) > 8
    data = pixels_in(f"{width-58},{height-57} 30x32")
    return data.count(bytes((20, 22, 26))) > 150


def shot(name):
    subprocess.check_call(["grim", SHOTS / (name + ".png")])


def snip(geometry):
    return json.loads(rot("snip", "--json", "--geometry", geometry))


def patient(take):
    """A capture waits a short time for the pile to leave. On a busy machine it may miss that, and is taken again."""
    for _ in range(0 if TIMED else 4):
        picture = take()
        if int(Path("wait").read_text()) < 140e6:
            return picture
        time.sleep(0.5)
    return take()


def plain(region):
    return patient(lambda: Path(rot("shot", "--geometry", region, "--format", "png")).read_bytes())


def picture(region):
    return patient(lambda: Path(snip(region)["path"]).read_bytes())


def clear():
    rot("recent", "clear")
    until(lambda: not pid(), "shelf did not exit")
    time.sleep(0.4)


def move(p, x, y):
    p.position(x, y)
    time.sleep(0.12)


def click(p, x, y):
    move(p, x, y)
    p.event(2, 272, 1)
    time.sleep(0.07)
    p.event(2, 272, 0)
    time.sleep(0.18)


def drag(p, single, items):
    receiver = subprocess.Popen(["./receiver", "one" if single else "all"], stdout=subprocess.PIPE)
    assert receiver.stdout.readline().strip() == b"READY"
    move(p, W - 100, H - 80)
    move(p, W - 100, H - HANDLE)
    if single:
        move(p, W - 112, H - ROW)
    p.event(2, 272, 1)
    time.sleep(0.08)
    move(p, W - 128, H - ROW if single else H - HANDLE)
    move(p, 535, 120)
    move(p, 560, 125)
    shot("drag-one" if single else "drag-all")
    p.event(2, 272, 0)
    assert receiver.wait(timeout=3) == 0
    expected = items[-1:] if single else items
    paths = [Path(item["path"]) for item in expected]
    raw = Path("received.uris").read_bytes()
    assert raw.endswith(b"\r\n")
    assert [Path(unquote(urlparse(line).path)) for line in raw.decode().split("\r\n")[:-1]] == paths
    for path, item in zip(paths, expected):
        assert hashlib.sha256(path.read_bytes()).hexdigest() == item["digest"]
    if single:
        assert Path("received.png").read_bytes() == paths[0].read_bytes()
    assert len(recent()) == 3
    time.sleep(0.45)


def check_drag(p):
    items = [snip(f"{i*140},100 320x240") for i in range(3)]
    until(badge, "no pile")
    time.sleep(0.4)
    rot("shelf")
    assert ctl("layers").count(b"namespace: rotulus-shelf,") == 1
    if SPINES:
        # The newest picture reached a running shelf, which must read its colour before showing the button.
        until(lambda: pixels_in("506,370 4x4") == pixels_in(f"{W-185},{H-75} 4x4"), "button wears the stripe's colour")
    shot("collapsed")
    move(p, W - 100, H - 80)
    time.sleep(0.3)
    shot("expanded")
    drag(p, True, items)
    if SCALE == 2:
        check_caption(p)
    drag(p, False, items)
    assert all(item["keep_until"] > time.time() * 1000 + 290000 for item in recent())
    move(p, W - 100, H - 80)
    click(p, W - (228 if SPINES else CLOSE[0]), H - CLOSE[1])
    until(lambda: not pid(), "close")
    assert len(recent()) == 3
    shelf = subprocess.Popen(["./rotulus", "shelf"])
    until(badge, "reopen")
    rot("shelf", "--hide")
    assert not badge()
    shot("hidden")
    rot("shelf", "--show")
    until(badge, "show")
    clear()
    assert shelf.wait(timeout=2) == 0
    print("one and three files, PNG bytes, order, protection, close and reopen passed")


def check_clear_in_drag(p):
    """The pile leaves the screen with its last picture, and the drag keeps the file."""
    source = snip(ELSEWHERE)
    until(badge, "pile before the drag")
    move(p, W - 100, H - 80)
    move(p, W - 112, H - ROW)
    p.event(2, 272, 1)
    time.sleep(0.08)
    move(p, W - 128, H - ROW)
    move(p, 535, 120)
    rot("recent", "clear")
    until(lambda: not badge(), "pile gone during the drag")
    assert pid() and Path(source["path"]).exists()
    p.event(2, 272, 0)
    until(lambda: not pid(), "end of the drag")


def wait_label(text):
    labels = Path("labels")
    until(lambda: labels.exists() and text in labels.read_text().splitlines(), f"missing label {text}")


def shown():
    return Path("labels").read_text().splitlines()


def open_card(p):
    # The pile opens with every picture closed until the pointer reaches one.
    move(p, W - 100, H - HANDLE)
    time.sleep(0.3)
    if "CHECK_LABELS" in os.environ:
        until(lambda: len(shown()) > 1, "the pile did not open")
        assert not {"Copy picture", "Save", "Remove"} & set(shown())
    move(p, W - 112, H - ROW)


def paste_png():
    return subprocess.check_output(["wl-paste", "-n", "-t", "image/png"])


def check_removal(p):
    move(p, 50, 50)
    items = [snip(f"{40+i*60},40 320x320") for i in range(4)]
    pictures = [Path(item["path"]).read_bytes() for item in items]
    until(badge, "pile for removal")
    copy, remove = action("copy", "text"), action("remove", "text")
    second = H - ROW - GAP
    move(p, W - 100, H - 80)
    move(p, W - 112, second)
    move(p, W - remove, second)
    # A double click takes one picture, and the next older one opens in its place.
    for _ in range(2):
        p.event(2, 272, 1)
        time.sleep(0.03)
        p.event(2, 272, 0)
        time.sleep(0.09)
    time.sleep(0.6)
    assert [item["id"] for item in recent()] == [items[i]["id"] for i in (3, 1, 0)]
    shot("removed-second")
    click(p, W - copy, second)
    assert paste_png() == pictures[1]
    # Removing the oldest leaves nothing beneath the pointer, so nothing opens.
    move(p, W - 112, second - GAP)
    os.environ["CHECK_LABELS"] = "1"
    click(p, W - remove, second - GAP)
    until(lambda: len(recent()) == 2, "oldest removed")
    time.sleep(0.4)
    shot("removed-oldest")
    move(p, W - 112, second)
    click(p, W - copy, second)
    assert paste_png() == pictures[1]
    del os.environ["CHECK_LABELS"]
    # Another program removes the open picture while the pointer rests on the pile.
    snip(f"{W-640},40 320x320")
    snip(ELSEWHERE)
    until(lambda: len(recent()) == 4, "four pictures")
    row = f"{W-160},{second-40} 60x80"
    move(p, 50, 50)
    time.sleep(0.6)
    move(p, W - 100, H - HANDLE)
    move(p, W - 112, second)
    move(p, W - 100, H - HANDLE)
    rot("recent", "remove", recent()[1]["id"])
    time.sleep(0.5)
    shot("removed-elsewhere")
    beside = f"{W-330},{second-40} 90x80"
    after = pixels_in(beside)
    move(p, 50, 50)
    time.sleep(0.6)
    move(p, W - 100, H - HANDLE)
    time.sleep(0.4)
    shot("opened-anew")
    until(lambda: after == pixels_in(beside), "a picture opened without the pointer")
    # The pointer leaves while the pile is hidden.
    rot("shelf", "--hide")
    move(p, 50, 50)
    rot("shelf", "--show")
    until(badge, "pile shown again")
    time.sleep(0.6)
    closed = pixels_in(row)
    clear()
    assert closed == pixels_in(row), "the pile stayed open without the pointer"
    print("one picture for each click, the next one opens in its place, nothing opens without the pointer")


def check_plain_shot(p):
    os.environ["CHECK_LABELS"] = "1"
    move(p, 50, 50)
    Path("labels").unlink(missing_ok=True)
    item = json.loads(rot("shot", "--geometry", ELSEWHERE, "--json"))
    assert item["scrollable"] is False
    for restart in (False, True):
        if restart:
            shelf = subprocess.Popen(["./rotulus", "shelf"])
        until(badge, "plain shot in pile")
        open_card(p)
        wait_label("Copy picture")
        shot("plain")
        assert "Scroll" not in Path("labels").read_text().splitlines()
        assert b"namespace: rotulus-scroll-button" not in ctl("layers")
        assert recent() == [item]
        refused = subprocess.run(
            ["./rotulus", "scroll", "--replaces", "last", "--duration", "0.1"], capture_output=True
        )
        assert refused.returncode == 2 and b"--replaces" in refused.stderr
        click(p, W - CLOSE[0], H - CLOSE[1])
        until(lambda: not pid(), "close plain shot")
        if restart:
            assert shelf.wait(timeout=3) == 0
        Path("labels").unlink()
        move(p, 50, 50)
    clear()
    del os.environ["CHECK_LABELS"]
    print("plain shot has no Scroll button, card action or replacement after publication and reopen")


def check_card_actions(p):
    os.environ["CHECK_LABELS"] = "1"
    move(p, 50, 50)
    source = snip(ELSEWHERE)
    until(badge, "card actions")
    copy, save, remove = (action(name, "text") for name in ("copy", "save", "remove"))
    move(p, W - 100, H - 80)
    move(p, W - 112, H - ROW)
    move(p, W - copy, H - ROW)
    shot("pointed")
    if not SPINES:
        # Between the picture and its actions, for longer than the pile stays open without the pointer.
        move(p, W - START + 8, H - ROW)
        time.sleep(1)
        assert "Copy picture" in shown(), "the pile closed between a picture and its actions"
    click(p, W - copy, H - ROW)
    assert subprocess.check_output(["wl-paste", "-n", "-t", "image/png"]) == Path(source["path"]).read_bytes()
    wait_label("Copied")
    if SPINES:
        move(p, W - save, H - ROW)
        wait_label("Save")
    shot("picture-copied")
    locked = Path.home() / "locked"
    locked.mkdir(mode=0o500)
    rot("config", "set", "output.directory", str(locked))
    click(p, W - save, H - ROW)
    wait_label("Could not save")
    shot("save-failed")
    assert "saved_path" not in recent()[0] and not list(locked.iterdir())
    rot("config", "set", "output.directory", "")
    click(p, W - save, H - ROW)
    wait_label("Saved")
    shot("saved")
    until(lambda: recent()[0].get("saved_path"), "save from card")
    assert Path(recent()[0]["saved_path"]).exists()
    wait_label("Save")
    store = Path(source["path"]).parent.parent
    store.chmod(0o500)
    try:
        click(p, W - copy, H - ROW)
        wait_label("Could not copy")
        shot("copy-failed")
        click(p, W - remove, H - ROW)
        wait_label("Could not remove")
        shot("remove-failed")
    finally:
        store.chmod(0o700)
    click(p, W - remove, H - ROW)
    until(lambda: not pid(), "remove from card")
    del os.environ["CHECK_LABELS"]
    assert not recent()
    print("copy picture, save and remove from card passed")


OFFER = "Needs a one-time 39 MB download"


def check_text(p):
    enable = action("text")
    home = Path.home()
    os.environ["XDG_AI_HOME"] = "/run/nested/ai"
    directory = Path("/run/nested/ai/providers")
    directory.mkdir(parents=True, exist_ok=True)
    program = Path("/run/nested/local")
    shutil.copyfile("tests/text_fake.py", program)
    program.chmod(0o700)
    offer = dict(
        method="text-recognition/1",
        variant="book",
        network="none",
        billing="free",
        inputs=["image/png"],
        languages=["zh"],
        features=[],
        download_bytes=38962707,
        license="MIT",
    )
    manifest = dict(schema="provider/1", id="local", name="Local", argv=[str(program)], offers=[offer])
    (directory / "local.json").write_text(json.dumps(manifest))
    calls = home / "calls"
    os.environ.update(TEXT_DELAY="1", TEXT_LARGE="1", CHECK_LABELS="1")
    rot("config", "set", "text.ask_download", "false")
    move(p, 50, 50)
    snip(ELSEWHERE)
    until(badge, "pile for text")
    open_card(p)
    until(lambda: calls.exists() and "status" in calls.read_text(), "checking provider")
    time.sleep(0.3)
    shot("download-disabled")
    assert "Enable text" not in Path("labels").read_text().splitlines()
    click(p, W - START - sum(WIDTHS) + 10, H - ROW)
    assert b"capturing" not in subprocess.run(["./rotulus", "status"], capture_output=True).stdout
    assert not (home / "book").exists() and "enable" not in calls.read_text()
    clear()
    rot("config", "set", "text.ask_download", "true")
    for change in [dict(download_bytes=38962708), dict(license="BSD-2-Clause")]:
        Path("labels").unlink(missing_ok=True)
        snip(ELSEWHERE)
        until(badge, "pile for changed offer")
        open_card(p)
        time.sleep(0.5)
        assert OFFER not in shown()
        move(p, W - enable, H - ROW)
        wait_label(OFFER)
        (directory / "local.json").write_text(json.dumps(manifest | dict(offers=[offer | change])))
        click(p, W - enable, H - ROW)
        wait_label("Try again")
        assert "enable" not in calls.read_text()
        clear()
        (directory / "local.json").write_text(json.dumps(manifest))
    snip(ELSEWHERE)
    until(badge, "pile for download")
    open_card(p)
    time.sleep(0.5)
    assert OFFER not in shown()
    shot("download-quiet")
    move(p, W - enable, H - ROW)
    wait_label(OFFER)
    shot("download-offer")
    click(p, W - enable, H - ROW)
    until(lambda: "enable" in calls.read_text(), "download button")
    wait_label("12 of 39 MB")
    shot("downloading")
    rot("shelf", "--hide")
    assert not badge() and not (home / "book").exists()
    rot("shelf", "--show")
    until(lambda: "serve" in calls.read_text(), "recognize after enable")
    time.sleep(0.4)
    shot("text-copied")

    def paste():
        return subprocess.check_output(["wl-paste", "-n", "-t", "text"], timeout=3).decode()

    assert paste() == "猫\n고양이"
    move(p, 40, 40)
    time.sleep(0.5)
    open_card(p)
    time.sleep(0.4)
    shot("text-ready")
    subprocess.run(["wl-copy", "other"], check=True)
    click(p, W - enable, H - ROW)
    until(lambda: paste() == "猫\n고양이", "copy ready text")
    assert calls.read_text().count("enable") == 1 and calls.read_text().count("serve") == 1
    clear()
    del os.environ["CHECK_LABELS"]
    print("download consent, progress, responsive hide, text copy and cached copy passed")


def check_button(p):
    move(p, 60, 60)
    source = snip(ELSEWHERE)
    until(badge, "pile beside button")
    time.sleep(0.6)
    assert b"namespace: rotulus-scroll-button" in ctl("layers")
    shot("button")

    def area():
        return subprocess.check_output(["grim", "-g", "256,368 96x44", "-t", "ppm", "-"])

    # The tail of the compositor's fade is one level away from the final picture for several frames.
    def settled():
        before = area()
        time.sleep(0.4)
        return before if area() == before else None

    visible = until(settled, "button did not settle")
    rot("shelf", "--hide")
    background = area()
    assert background != visible
    rot("shelf", "--show")
    until(lambda: area() == visible, "button after show")
    side = int(320 * SCALE)
    x = int(40 * SCALE)
    Path("patterns").write_bytes(b"".join(expected_doc_row_rgba(x, y, side) for y in range(x, x + side)))
    click(p, 304, 389)
    until(
        lambda: b"capturing" in subprocess.run(["./rotulus", "status"], capture_output=True).stdout,
        "button click",
    )
    stop = until(settled, "Stop did not settle")
    assert stop not in (background, visible), "the button does not offer to stop"
    shot("stop")
    click(p, 304, 389)
    until(lambda: recent()[0]["kind"] == "scroll", "scroll publication")
    until(lambda: area() == background, "Stop stayed after the scroll")
    (record,) = recent()
    assert record["replaces"] == source["id"] and record["digest"] == source["digest"]
    assert record["geometry"] == source["geometry"]
    shot("replaced")
    clear()
    snip(f"0,0 {W}x{H}")
    until(badge, "pile with no room")
    assert b"namespace: rotulus-scroll-button" not in ctl("layers")
    clear()
    print("Scroll button, clean same-region replacement and no-room fallback passed")


def scrolling():
    return b"capturing" in subprocess.run(["./rotulus", "status"], capture_output=True).stdout


def commands():
    names = [path.read_bytes() for path in Path("/proc").glob("[0-9]*/cmdline") if path.exists()]
    return [name for name in names if name.startswith(b"./rotulus")]


def check_stop(p):
    """Every scroll can be ended where it is captured, and from the pile."""
    os.environ["CHECK_LABELS"] = "1"
    offers = lambda: b"namespace: rotulus-scroll-button" in ctl("layers")
    begin = lambda region=ELSEWHERE: (rot("scroll", "--geometry", region), until(scrolling, "no scroll"))
    move(p, W // 2, H - 60)
    plain_digest = snip(ELSEWHERE)["digest"]
    clear()
    for enabled in ("false", "true"):
        rot("config", "set", "shelf.enabled", enabled)
        begin()
        until(offers, "a scroll without a pile offers no Stop")
        time.sleep(0.5)
        assert not pid(), "the pile came with the scroll"
        shot("stop-alone")
        click(p, 304, 389)
        until(lambda: not scrolling(), "Stop did not end the scroll")
        until(lambda: recent(), "no picture of the scroll")
        (item,) = recent()
        assert item["kind"] == "scroll" and item["digest"] == plain_digest, "Stop is in the picture"
        if enabled == "false":
            until(lambda: not commands() and not offers(), "something of the scroll goes on")
            assert not pid()
            rot("recent", "clear")
    until(badge, "no pile after the scroll")
    # The whole pile is a button during a scroll. It opens again with the next movement.
    begin()
    wait_label("Stop scroll")
    time.sleep(0.4)
    move(p, W - 100, H - 80)
    time.sleep(0.5)
    shot("stop-pile")
    assert "Copy picture" not in shown() and "Drag to take this picture" not in shown()
    click(p, W - 104, H - 84)
    until(lambda: not scrolling() and len(recent()) == 2, "the pile did not end the scroll")
    until(lambda: "Stop scroll" not in shown() and "Saving" not in shown(), "the pile still offers to stop")
    assert recent()[0]["digest"] == plain_digest
    move(p, W - 100, H - HANDLE)
    move(p, W - 112, H - ROW)
    wait_label("Copy picture")
    # A button in a place of its own stays there, unless that is in the region.
    rot("config", "set", "scroll.button", "50% 0%")
    assert rot("config", "get", "scroll.button") == "50.0% 0.0%"
    rot("shelf")
    move(p, 50, H - 50)
    for region, x in [(ELSEWHERE, (W - 112) // 2), (f"{W // 2 - 100},0 300x200", W // 2 + 200 - 112)]:
        begin(region)
        until(offers, "no Stop in a fixed place")
        time.sleep(0.3)
        line = next(l for l in ctl("layers").decode().splitlines() if "rotulus-scroll-button" in l)
        assert int(re.search(r"xywh: (-?\d+)", line)[1]) == x, (line, x)
        rot("finish")
        until(lambda: not scrolling(), "scroll did not end")
        time.sleep(0.4)
    # In the place of the pile it lies over it, whichever of the two came first.
    rot("config", "set", "scroll.button", "100% 100%")
    rot("shelf")
    until(badge, "no pile")
    begin()
    until(offers, "the pile hides Stop")
    time.sleep(0.6)
    shot("stop-over-pile")
    click(p, W - 40, H - 28)
    until(lambda: not scrolling(), "Stop over the pile did not end the scroll")
    time.sleep(0.4)
    rot("config", "set", "scroll.button", "box")
    del os.environ["CHECK_LABELS"]
    clear()
    print("a scroll ends from its own button and from the pile, and neither is in the picture")


def check_carry(p):
    """The right button takes the pile somewhere else, and nothing but the pile."""
    place = lambda: rot("config", "get", "shelf.place")

    def folded():
        x, y, w, h = map(int, re.search(rb"xywh: (-?\d+) (-?\d+) (\d+) (\d+), [^\n]*rotulus-shelf,", ctl("layers")).groups())
        return (x, y) if w < 400 and h < 300 else None

    def pull(start, end, steps=12, wait=2, pause=0):
        move(p, *start)
        time.sleep(wait)
        p.event(2, 273, 1)
        time.sleep(pause)
        for i in range(1, steps + 1):
            p.position(*(int(a + (b - a) * i / steps) for a, b in zip(start, end)))
            time.sleep(0.012)

    snip(ELSEWHERE)
    kept = [item["id"] for item in (snip("200,60 240x320"), *recent())]
    until(badge, "no pile")
    move(p, 50, 60)
    before = until(folded, "the pile is not folded")
    hold = W - 100, H - HANDLE
    pull(hold, (hold[0] - 170, hold[1] - 90))
    time.sleep(0.3)
    shot("carried")
    assert place() == "bottom-right", "the place was saved before the button was up"
    p.event(2, 273, 0)
    until(lambda: place() != "bottom-right", "the place was not saved")
    after = until(folded, "the pile did not stay folded", 0.6)
    assert all(abs(b - a - d) <= 2 for a, b, d in zip(before, after, (-170, -90))), (before, after)
    shot("put-down")
    # It opens where it is now. A click with the right button does nothing.
    time.sleep(0.8)
    x, y = hold[0] - 172, hold[1] - 92
    move(p, x, y)
    until(lambda: not folded(), "the pile does not open")
    there = place()
    p.event(2, 273, 1)
    time.sleep(0.1)
    p.event(2, 273, 0)
    time.sleep(0.3)
    assert place() == there and not folded()
    # From an open picture, across the middle of the screen, and back into the corner with a pointer that goes too far.
    pull((x, y), (W // 2 - 200, 150), 5)
    time.sleep(0.2)
    shot("carried-far")
    p.event(2, 273, 0)
    until(lambda: place() != there, "the second place was not saved")
    across, down = (float(share.strip("%")) for share in place().split())
    assert across < 50 and down < 50, place()
    move(p, 5, H - 5)
    x, y = until(folded, "the pile did not fold")
    pull((x + 90, y + (HANDLE if ROLL else 96)), (W - 1, H - 1), 5)
    p.event(2, 273, 0)
    until(lambda: place() == "bottom-right", "it does not stop in the corner")
    move(p, 50, 60)
    assert until(folded, "the pile did not fold in the corner") == before
    assert [item["id"] for item in recent()] == kept[1:]
    # A pile that has just appeared, and which the compositor still moves into its place.
    clear()
    snip(ELSEWHERE)
    until(pid, "no pile")
    # The time of the Scroll button runs out meanwhile, which must not end the drag.
    pull(hold, (hold[0] - 170, hold[1] - 90), wait=0.2, pause=0.3)
    time.sleep(5.5)
    assert place() == "bottom-right", "the pile was let go with the button still down"
    p.event(2, 273, 0)
    until(lambda: place() != "bottom-right", "the third place was not saved")
    after = until(folded, "the pile did not stay folded", 0.6)
    assert all(abs(b - a - d) <= 2 for a, b, d in zip(before, after, (-170, -90))), (before, after)
    print("the pile goes where the right button drags it")


def check_pixels(p, client):
    move(p, 50, 60)
    side = int(320 * SCALE)
    rows = [expected_doc_row_rgba(PW - side, y, side) for y in range(PH - side, PH + 128)]
    expected = b"".join(rows[:side])
    source = snip(CORNER)
    reference = Path(source["path"]).read_bytes()
    assert decode_png_rgba(Path(source["path"])) == (side, side, expected)
    for _ in range(20):
        until(badge, "pile before snip")
        assert picture(CORNER) == reference
    assert plain(CORNER) == reference
    print("20 overlapping snips and shot pixel exact")
    # Probe each outer edge and the clearance around the pile.
    beside = [f"{W-291},{H-200} 100x200", f"{W-191},{H-262} 191x100", f"{W-240},{H-9} 240x9"]
    if PILLS:
        beside = [f"{W-300},{H-200} 100x200", f"{W-191},{H-280} 191x100", f"{W-150},{H-3} 90x3"]
    elif BITS:
        beside += [f"{W-216},{H-75} 26x32", f"{W-100},{H-18} 64x8"]
    elif ROLL:
        beside += [f"{W-252},{H-46} 28x24", f"{W-100},{H-14} 64x8"]
    elif LIQUID or WATER:
        beside += [f"{W-240},{H-80} 28x40", f"{W-150},{H-3} 90x3", f"{W-7},{H-90} 7x60"]
    elif SPINES:
        beside += [f"{W-250},{H-75} 25x32", f"{W-225},{H-75} 12x32", f"{W-27},{H-100} 27x64"]
    clean = []
    for region in beside:
        clear()
        clean.append(Path(snip(region)["path"]).read_bytes())
    clear()
    for _ in range(3):
        snip(ELSEWHERE)
    for region, pixels in zip(beside, clean):
        until(badge, "pile beside the snip")
        assert Path(snip(region)["path"]).read_bytes() == pixels, region
    print("Snips beside the pile pixel exact")
    Path("patterns").write_bytes(b"".join(b"".join(rows[i : i + side]) for i in range(0, 129, 16)))
    Path("frames").unlink(missing_ok=True)
    for how, geom in [("finish", CORNER), ("cancel", CORNER), ("kill", CORNER), ("elsewhere", ELSEWHERE)]:
        until(badge, "pile before scroll")
        Path("ready").unlink(missing_ok=True)
        env = dict(os.environ, CHECK_FRAMES="1") if how == "finish" else None
        scroll = subprocess.Popen(
            [
                "./rotulus",
                "scroll",
                "--geometry",
                geom,
                "--foreground",
                "--ready-file",
                "ready",
                "--no-overlay",
                "--json",
            ],
            env=env,
            stdout=subprocess.PIPE,
        )
        until(lambda: Path("ready").exists(), "scroll did not start")
        assert badge() == (how == "elsewhere"), how
        if how == "finish":
            shot("scroll-hidden")
            for offset in range(16, 129, 16):
                client.stdin.write(f"VIEW 0 {offset}\n".encode())
                client.stdin.flush()
                assert client.stdout.readline()
                time.sleep(0.09)
            scroll.send_signal(signal.SIGUSR1)
            assert scroll.wait(timeout=5) == 0
            frames = Path("frames").stat().st_size
            assert frames >= 5
            print(f"{frames} scroll frames checked before stitching")
        else:
            scroll.send_signal(signal.SIGKILL if how == "kill" else signal.SIGTERM)
            assert scroll.wait(timeout=3) == (-9 if how == "kill" else 130)
        until(badge, "pile did not return after " + how)
    print("finish, cancel, killed scroll and non-intersecting scroll passed")
    clear()
    Path("ready").unlink(missing_ok=True)
    scroll = subprocess.Popen(
        ["./rotulus", "scroll", "--geometry", CORNER, "--foreground", "--ready-file", "ready", "--no-overlay"]
    )
    until(lambda: Path("ready").exists(), "scroll before shelf")
    snip(ELSEWHERE)
    time.sleep(0.5)
    assert not badge()
    scroll.kill()
    scroll.wait(timeout=3)
    until(badge, "pending snip after scroll")
    print("new shelf waited for a running scroll")
    clear()
    direct = ["scroll", "--geometry", ELSEWHERE, "--duration", "0.1", "--no-overlay"]
    rot(*direct, "-o", "kept.png")
    rot("config", "set", "shelf.enabled", "false")
    rot(*direct)
    rot("config", "set", "shelf.enabled", "true")
    time.sleep(0.3)
    assert not badge() and [item["kind"] for item in recent()] == ["scroll"]
    rot(*direct)
    until(badge, "pile after a direct scroll")
    assert [item["kind"] for item in recent()] == ["scroll"] * 2
    print("a direct scroll opened the pile, unless it was saved elsewhere or the pile is off")
    clear()


def check_failure():
    snip(ELSEWHERE)
    owner = until(pid, "shelf for timeout")
    until(badge, "pile before stall")
    os.kill(owner, signal.SIGSTOP)
    start = time.monotonic()
    snip(ELSEWHERE)
    stalled = (time.monotonic() - start) * 1000
    waited = int(Path("wait").read_text()) / 1e6
    assert 140 <= waited and (waited <= 153 or not TIMED), waited
    assert stalled < 260 or not TIMED, stalled
    start = time.monotonic()
    app = subprocess.Popen(
        ["./rotulus", "shot", "--geometry", ELSEWHERE, "--format", "png"], stdout=subprocess.PIPE
    )
    time.sleep(0.03)
    os.kill(owner, signal.SIGKILL)
    assert app.wait(timeout=2) == 0
    killed = (time.monotonic() - start) * 1000
    assert killed < 150 or not TIMED, killed
    print(
        f"shelf wait {waited:.2f} ms, whole command with stopped shelf {stalled:.1f} ms, killed in flight {killed:.1f} ms"
    )
    clear()


def check_idle():
    owner = until(pid, "shelf for idle")
    time.sleep(0.8)
    proc = Path(f"/proc/{owner}")
    ticks = lambda: sum(map(int, (proc / "stat").read_text().split()[13:15]))
    settled = time.monotonic() + 10
    usage = (proc / "smaps_rollup").read_text()
    rss = re.search(r"Rss:\s+(\d+)", usage)[1]
    private = sum(int(i) for i in re.findall(r"Private_(?:Dirty|Clean):\s+(\d+)", usage))
    switches = lambda: int(re.search(r"\nvoluntary_ctxt_switches:\s+(\d+)", (proc / "status").read_text())[1])
    while True:
        before, first = ticks(), switches()
        time.sleep(1)
        if (ticks(), switches()) == (before, first) or TIMED or time.monotonic() > settled:
            break
    after = ticks()
    print(
        f"RSS {rss} KiB private {private} KiB, idle {after-before} ticks, {switches()-first} voluntary switches/s"
    )
    assert before == after and switches() == first


def check_selection(p):
    width, height = p.desktop
    move(p, 50, 50)
    rot("config", "set", "shelf.hint", "false")  # The tip goes away by itself, perhaps between two pictures.
    for x in (40, 180, 320):
        snip(f"{x},40 284x180")
    until(lambda: badge(width, height), "pile for selection")
    move(p, width - 100, height - 80)
    time.sleep(0.4)

    def frame(row):
        return pixels_in(f"{width-384},{height-row-55} 362x110")

    def settled():
        pair = frame(ROW), frame(ROW + GAP)
        time.sleep(.4)
        return pair if pair == (frame(ROW), frame(ROW + GAP)) else None

    move(p, width - 112, height - ROW)
    selected, plain = until(settled, "initial selection not settled")
    move(p, width - 112, height - ROW - GAP)
    newest, middle = until(settled, "middle card not settled")
    assert selected != newest and plain != middle
    move(p, width - 112, height - ROW)
    assert until(settled, "selection did not return") == (selected, plain)
    clear()
    rot("config", "set", "shelf.hint", "true")
    print(f"scale {SCALE} unselected card matches fresh drawing")


def check_large(p):
    from snip import wait_for_selector

    ctl("eval", f'hl.monitor({{output="WAYLAND-1",mode="2560x1440@60",position="0x0",scale={SCALE}}})')
    time.sleep(0.6)
    p.desktop = int(2560 / SCALE), int(1440 / SCALE)
    p.region = 80, 60, int(1920 / SCALE), int(1080 / SCALE)
    client = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    assert client.stdout.readline().startswith(b"READY 2560 1440 ")
    time.sleep(0.8)
    check_selection(p)
    timings = []
    for i in range(5):
        clear()
        Path("drawn").unlink(missing_ok=True)
        app = subprocess.Popen(["./rotulus", "snip"], stdout=subprocess.PIPE)
        wait_for_selector(app, b"rotulus-select")
        start = p.drag()
        assert app.wait(timeout=4) == 0
        until(lambda: Path("drawn").exists() and Path("drawn").stat().st_size, "thumbnail")
        timings.append(round((int(Path("drawn").read_text().split()[0]) - start) / 1e6, 1))
    print(f"scale {SCALE} cold release to drawn 1080p thumbnail ms {timings}")
    check_idle()
    if SCALE == 1.25:
        ctl("eval", 'hl.monitor({output="second",mode="2560x1440@165",position="2048x0",scale=1})')
        ctl("output", "create", "headless", "second")
        time.sleep(0.6)
        print([line for line in ctl("monitors").decode().splitlines() if "2560x" in line or "scale:" in line])

        def on_second():
            return (
                b"namespace: rotulus-shelf,"
                in ctl("layers").partition(b"Monitor second:")[2].split(b"Monitor ")[0]
            )

        snip("2160,60 320x320")
        until(on_second, "pile did not follow the capture")
        ctl("dispatch", 'hl.dsp.dpms({action="disable",monitor="second"})')
        time.sleep(0.4)
        assert b"dpmsStatus: 0" in ctl("monitors")
        p.desktop = 4608, 1440
        p.region = 80, 60, 320, 240
        app = subprocess.Popen(["./rotulus", "snip"], stdout=subprocess.PIPE)
        wait_for_selector(app, b"rotulus-select")
        start = p.drag()
        assert app.wait(timeout=3) == 0
        print(f"sleeping second output, release to snip {(time.monotonic_ns()-start)/1e6:.1f} ms")
        until(lambda: pid() and not on_second(), "shelf did not move to awake output")
        ctl("output", "remove", "second")
        time.sleep(0.4)
    client.communicate(b"QUIT\n", timeout=3)
    clear()


def check_caption(p):
    region = f"{W-326},{H-(50 if SPINES else 76 if ROLL else 80 if LIQUID or WATER or PILLS else 60)} 80x20"

    def capture():
        return plain(region)

    move(p, 50, 50)
    time.sleep(.45)
    clean = capture()
    start = time.monotonic()
    move(p, W - 100, H - 80)
    move(p, W - 100, H - HANDLE)
    time.sleep(.35)
    shown = pixels_in(region)
    drawn = Path("drawn")
    drawn.write_text("")
    time.sleep(max(0, start + 4.17 - time.monotonic()))
    screenshot = subprocess.Popen(["grim", SHOTS / "leaving.png"])
    time.sleep(0.04)
    damages = [int(line.split()[2]) for line in drawn.read_text().splitlines()]
    assert damages and 0 < max(damages) < 100000, damages
    assert time.monotonic() < start + 4.35 or not TIMED
    assert capture() == clean
    assert screenshot.wait(timeout=3) == 0
    time.sleep(.6)
    assert pixels_in(region) != shown and capture() == clean
    check_idle()
    print("drag hint left, captures during and after were exact")


def check_glass(p):
    """The plugin leaves and returns under an open pile, which must repaint both ways."""
    move(p, 50, 50)
    for x in (40, 180):
        snip(f"{x},40 284x180")
    until(badge, "pile for glass")
    move(p, W - 100, H - 80)
    move(p, W - 112, H - ROW)
    time.sleep(0.6)
    region = f"{W-504},{H-ROW-26} 306x52"

    def settled():
        before = pixels_in(region)
        time.sleep(0.3)
        return before if pixels_in(region) == before else None

    glass = until(settled, "glass did not settle")
    shot("glass")
    library = os.path.abspath("umber-glass-hyprland.so")
    ctl("plugin", "unload", library)
    painted = until(settled, "painted look did not settle")
    shot("painted")
    assert painted != glass
    ctl("plugin", "load", library)
    until(lambda: settled() == glass, "glass did not return")
    clear()
    print("glass left and returned under an open pile")


def corners(p):
    move(p, 50, 50)
    for geometry in ["70,10 184x320", "160,40 300x200", "320,80 300x200", "480,80 300x200"]:
        snip(geometry)
    owner = until(pid, "pile for corners")
    for corner in ("bottom-right", "top-left", "top-right", "bottom-left"):
        rot("config", "set", "shelf.corner", corner)
        rot("shelf")
        time.sleep(.45)
        x = 110 if "left" in corner else W - 110
        y = lambda d: d if "top" in corner else H - d
        move(p, x, y(80))
        time.sleep(.4)
        move(p, x, y(ROW + GAP))
        shot(corner)
        move(p, W // 2, H // 2)
        time.sleep(.45)
    rot("config", "set", "shelf.corner", "bottom-right")
    rot("config", "set", "shelf.hint", "false")
    assert rot("config", "get", "shelf.hint") == "false"
    rot("config", "set", "shelf.skin", "one-bit" if ROLL else "roll")
    rot("shelf")
    time.sleep(.5)
    assert pid() == owner
    move(p, W - 100, H - 80)
    time.sleep(.5)
    shot("switched")
    rot("config", "set", "shelf.skin", SKIN)
    rot("config", "set", "shelf.hint", "true")
    snip(ELSEWHERE)
    until(badge, "skin restored on capture")
    assert pid() == owner
    clear()


def more_actions(p):
    check_removal(p)
    check_button(p)
    if SCALE == 2:
        corners(p)


def main():
    clear()
    assert rot("config", "get", "shelf.enabled") == "true"
    assert rot("config", "get", "shelf.corner") == rot("config", "get", "shelf.place") == "bottom-right"
    assert rot("config", "get", "shelf.hint") == "true"
    assert rot("config", "get", "shelf.skin") == "spines"
    assert rot("config", "get", "shelf.colour") == "auto"
    rot("config", "set", "shelf.color", "#2f7fae")
    assert rot("config", "get", "shelf.colour") == "#2F7FAE"
    rot("config", "set", "shelf.colour", "auto")
    assert rot("config", "get", "shelf.color") == "auto"
    rot("config", "set", "shelf.skin", SKIN)
    assert rot("config", "get", "shelf.skin") == SKIN
    assert rot("config", "get", "shelf.size") == "medium"
    for key in ["corner", "place", "enabled", "skin", "hint", "colour", "color", "size"]:
        assert (
            subprocess.run(
                ["./rotulus", "config", "set", "shelf." + key, "bad"], capture_output=True
            ).returncode
            == 2
        )
    client = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    assert client.stdout.readline().startswith(b"READY")
    time.sleep(0.4)
    p = Drag(W, H)
    assert ctl("eval", "hl.config({animations={enabled=true}})").strip() == b"ok"
    if SCALE == 2:
        p.desktop = (640, 360)
        snip("40,40 200x120")
        until(lambda: badge(640, 360), "double scale")
        move(p, 540, 280)
        time.sleep(0.5)
        shot("small")
        if SPINES:
            assert b"440 276" in ctl("layers")
        else:
            assert b"640 " in ctl("layers")
        clear()
        client.communicate(b"QUIT\n", timeout=3)
        print("double-scale pile and expansion passed")
        ctl("eval", 'hl.monitor({output="WAYLAND-1",mode="2560x1440@60",position="0x0",scale=2})')
        time.sleep(.6)
        p.desktop = W, H
        client = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        assert client.stdout.readline().startswith(b"READY 2560 1440 ")
        time.sleep(.6)
    # Loading a plugin reloads the configuration, which would undo the larger output of scale 2.
    if GLASS and SCALE != 2:
        check_glass(p)
    if sys.argv[2:3] == ["text"]:
        check_text(p)
        client.communicate(b"QUIT\n", timeout=3)
        return
    if sys.argv[2:3] == ["carry"]:
        check_carry(p)
        client.communicate(b"QUIT\n", timeout=3)
        return
    if sys.argv[2:3] == ["stop"]:
        check_stop(p)
        client.communicate(b"QUIT\n", timeout=3)
        return
    if sys.argv[2:3] == ["removal"]:
        more_actions(p)
        client.communicate(b"QUIT\n", timeout=3)
        return
    if sys.argv[2:3] == ["pixels"]:
        check_pixels(p, client)
        check_failure()
        client.communicate(b"QUIT\n", timeout=3)
        check_large(p)
        return
    check_drag(p)
    check_clear_in_drag(p)
    check_plain_shot(p)
    check_card_actions(p)
    client.communicate(b"QUIT\n", timeout=3)


if __name__ == "__main__":
    main()
