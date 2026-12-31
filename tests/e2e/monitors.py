"""Captures that touch two outputs of different scales, inside the isolated Hyprland harness."""

import json
from pathlib import Path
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
    check_stays()
    check_stop_beside()
    rot("recent", "clear")
    client.kill()


if __name__ == "__main__":
    main()
