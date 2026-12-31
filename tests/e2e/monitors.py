"""Captures that touch two outputs of different scales, inside the isolated Hyprland harness."""

import json
from pathlib import Path
import re
import subprocess
import time

from selector import Drag, NAMESPACE, SCALE, ctl
from snip import recent, rot, wait_for_selector
from verify import decode_png_rgba

W, H = int(1280 / SCALE), int(720 / SCALE)
SECOND = 1280, 720


def until(test, what, seconds=10):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        result = test()
        if result:
            return result
        time.sleep(0.02)
    raise AssertionError(what)


def pile_on():
    """The name of the output that shows the pile."""
    for part in ctl("layers").decode().split("Monitor ")[1:]:
        if "namespace: rotulus-shelf," in part:
            return part.split(":")[0]
    return None


def pixels(path):
    return decode_png_rgba(Path(path))


def snip(geometry):
    return json.loads(rot("snip", "--json", "--geometry", geometry))


def check_across(p):
    """The sharper output keeps its pixels, and the other one fills the rest at the same scale."""
    p.region = W - 200, 100, 500, 240
    before = len(recent())
    app = subprocess.Popen(["./rotulus", "snip", "--json"], stdout=subprocess.PIPE)
    wait_for_selector(app, NAMESPACE)
    p.drag()
    assert app.wait(timeout=5) == 0
    item = json.loads(app.stdout.read())
    assert item["geometry"] == p.geometry and item["scale"] == SCALE and len(recent()) == before + 1
    until(pile_on, "no pile after a capture across two outputs")
    width, height, across = pixels(item["path"])
    assert (width, height) == (int(500 * SCALE), int(240 * SCALE))
    w, h, left = pixels(snip(f"{W-200},100 200x240")["path"])
    assert h == height
    for y in range(0, h, 7):
        assert across[y * width * 4 : (y * width + w) * 4] == left[y * w * 4 : (y + 1) * w * 4], y
    # The second output shows one colour, which stays that colour.
    _, _, plain = pixels(snip(f"{W+20},120 20x20")["path"])
    colour = plain[:4]
    for y in range(0, h, 7):
        assert across[(y * width + w) * 4 : (y + 1) * width * 4] == colour * (width - w), y
    print("a picture across two scales is exact on the sharper output and whole on the other")


def check_scroll_across():
    before = recent()[0]["id"]
    rot("scroll", "--geometry", f"{W-200},100 500x200")
    status = lambda: subprocess.run(["./rotulus", "status"], capture_output=True).stdout
    until(lambda: b"capturing" in status(), "no scroll across two outputs")
    time.sleep(0.3)
    rot("finish")
    until(lambda: recent()[0]["id"] != before and recent()[0]["kind"] == "scroll", "no scroll picture")
    print("a scroll across two scales ends with a picture")


def check_stays():
    """Only a new picture takes the pile to another output, not the removal of the newest one."""
    rot("recent", "clear")
    until(lambda: not pile_on(), "the pile stayed")
    snip("100,100 200x200")
    until(lambda: pile_on() == "WAYLAND-1", "no pile on the first output")
    snip(f"{W+100},100 200x200")
    until(lambda: pile_on() == "second", "the pile did not follow a capture")
    rot("recent", "remove", recent()[0]["id"])
    time.sleep(0.5)
    assert pile_on() == "second", "the pile left with a removed picture"
    snip("100,300 200x200")
    until(lambda: pile_on() == "WAYLAND-1", "the pile did not follow the next capture")
    print("the pile goes to a new picture and stays when one is removed")


def check_stop_beside():
    """A region that fills one output has its Stop button on the other one."""
    place = f"{W},{H - 58} 112x58"
    look = lambda: subprocess.check_output(["grim", "-g", place, "-t", "ppm", "-"])
    bare = look()
    where = lambda: [part.split(":")[0] for part in ctl("layers").decode().split("Monitor ")[1:] if "rotulus-scroll-button" in part]
    rot("scroll", "--geometry", f"0,0 {W}x{H}")
    until(lambda: where() == ["second"], "no Stop button on the other output")
    until(lambda: look() != bare, "the button is not to be seen")
    rot("finish")
    until(lambda: look() == bare, "Stop stayed")
    print("a scroll of a whole output is stopped from the other one")


def view(client, y):
    client.stdin.write(f"VIEW 0 {y}\n".encode())
    client.stdin.flush()
    assert client.stdout.readline().startswith(b"SHOWN")


def scroll_part(first, second, turns):
    """Scrolls one window after the other during a capture across both outputs. Returns the picture as rows of bytes."""
    for client in (first, second):
        view(client, 0)
    time.sleep(0.3)
    before = recent()[0]["id"]
    rot("scroll", "--geometry", f"{W-400},100 800x400")
    until(lambda: b"capturing" in subprocess.run(["./rotulus", "status"], capture_output=True).stdout, "no scroll")
    time.sleep(0.4)
    for client in turns:
        for i in range(1, 21):
            view(client, i * 30)
            time.sleep(0.03)
        time.sleep(0.2)
    rot("finish")
    until(lambda: recent()[0]["id"] != before and recent()[0]["kind"] == "scroll", "no scroll picture")
    Path(f"beside-{len(turns)}-{turns[0] is second}.png").write_bytes(Path(recent()[0]["path"]).read_bytes())
    width, height, data = pixels(recent()[0]["path"])
    assert width == 800 * SCALE, width
    return height, [data[y * width * 4 : (y + 1) * width * 4] for y in range(height)]


def check_scroll_beside(first, second):
    """Of a region across both outputs only one scrolls, or first one and then the other."""
    view(first, 0)
    view(second, 0)
    time.sleep(0.3)
    low = int(400 * SCALE)
    half = low * 4
    width, _, data = pixels(snip(f"{W-400},100 800x400")["path"])
    still = [data[y * width * 4 : (y + 1) * width * 4] for y in range(low)]
    long = low + 600 * SCALE
    height, rows = scroll_part(first, second, [second])
    assert abs(height - long) <= 2, (height, long)
    assert all(rows[y][:half] == still[y][:half] for y in range(low)), "the still output is damaged"
    height, rows = scroll_part(first, second, [first])
    assert abs(height - low - 600) <= 40, (height, low + 600)
    wrong = [y for y in range(low) if rows[y][half + 8 :] != still[y][half + 8 :]]
    assert not wrong, ("the still output is damaged", len(wrong), wrong[:5])
    height, rows = scroll_part(first, second, [first, second])
    assert abs(height - long) <= 2, (height, long)
    print("one output scrolls beside a still one, and both one after the other")


def check_carry_over(p):
    """The right button takes the pile to the other output, where it stays when the next picture is of the first."""
    until(lambda: subprocess.run(["./rotulus", "status"], capture_output=True).returncode == 1, "a scroll is left")
    time.sleep(0.5)
    rot("recent", "clear")
    until(lambda: not pile_on(), "a pile without pictures")
    ctl("eval", "hl.config({animations={enabled=true}})")
    first = json.loads(ctl("monitors", "-j"))
    first = next(m["name"] for m in first if m["x"] == 0)
    snip("40,40 300x200")
    snip("80,60 300x200")
    until(pile_on, "no pile")
    time.sleep(1)
    place = lambda: rot("config", "get", "shelf.place")

    def pull(start, end, steps=20):
        p.position(*start)
        time.sleep(2)
        p.event(2, 273, 1)
        for i in range(1, steps + 1):
            p.position(*(int(a + (b - a) * i / steps) for a, b in zip(start, end)))
            time.sleep(0.02)

    def looks(name):
        return subprocess.check_output(["grim", "-o", name, "-t", "ppm", "-"])

    p.position(5, 5)
    time.sleep(1)
    empty = looks("second")
    pull((W - 100, H - 80), (W + 500, 300))
    time.sleep(0.5)
    shown = looks("second")
    assert shown != empty, "the pile does not show on the other output during the drag"
    p.event(2, 273, 0)
    until(lambda: place() != "bottom-right", "the place was not saved")
    until(lambda: ctl("layers").count(b"namespace: rotulus-shelf,") == 1, "two surfaces are left")
    assert pile_on() == "second"
    p.position(W + 20, 700)
    time.sleep(1)
    snip("120,60 300x200")
    time.sleep(0.6)
    assert pile_on() == "second", "the next picture takes the pile away"
    # It opens there, and goes back the same way.
    x, y = W + 500, 300
    p.position(x, y)
    time.sleep(1)
    width = lambda: max(int(w) for w in re.findall(r"xywh: \S+ \S+ (\d+) \d+, [^\n]*rotulus-shelf,", ctl("layers").decode()))
    assert width() > 400, "the pile does not open on the other output"
    pull((x, y), (W - 1, H - 1))
    p.event(2, 273, 0)
    until(lambda: place() == "bottom-right" and pile_on() == first, "the pile does not come back")
    # There and back in one go.
    pull((W - 100, H - 80), (W + 300, 400), 6)
    pull_back = [(W + 300 - 60 * i, 400) for i in range(1, 10)]
    for at in pull_back:
        p.position(*at)
        time.sleep(0.02)
    p.event(2, 273, 0)
    until(lambda: place() != "bottom-right", "the second place was not saved")
    until(lambda: ctl("layers").count(b"namespace: rotulus-shelf,") == 1, "two surfaces are left")
    assert pile_on() == first and len(recent()) == 3
    rot("config", "set", "shelf.place", "bottom-right")
    ctl("eval", "hl.config({animations={enabled=false}})")
    print("the pile is carried to the other output and back")


def main():
    client = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    assert client.stdout.readline().startswith(b"READY")
    ctl("eval", f'hl.monitor({{output="second",mode="{SECOND[0]}x{SECOND[1]}@60",position="{W}x0",scale=1}})')
    ctl("output", "create", "headless", "second")
    time.sleep(0.8)
    ctl("dismissnotify", "-1")
    p = Drag(W + SECOND[0], max(H, SECOND[1]))
    check_across(p)
    check_scroll_across()
    ctl("eval", 'hl.dispatch(hl.dsp.focus({monitor="second"}))')
    other = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    assert other.stdout.readline().startswith(b"READY")
    time.sleep(0.5)
    ctl("dismissnotify", "-1")
    p.position(5, H - 5)
    check_scroll_beside(client, other)
    other.kill()
    other.wait()
    time.sleep(0.5)
    check_stays()
    check_stop_beside()
    check_carry_over(p)
    rot("recent", "clear")
    client.kill()


if __name__ == "__main__":
    main()
