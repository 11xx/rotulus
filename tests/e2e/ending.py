"""The ways to end a scroll that need no surface, and the key that toggles the pile, inside the isolated Hyprland."""

import json
import os
from pathlib import Path
import signal
import subprocess
import time

from selector import ctl
from snip import recent, rot

REGION = "40,40 320x320"
LOG = Path("escapes")


def until(test, what, seconds=10):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        result = test()
        if result:
            return result
        time.sleep(0.02)
    raise AssertionError(what)


def status():
    return subprocess.run(["./rotulus", "status"], capture_output=True, text=True).stdout


def shortcuts():
    return sum(bind["key"].lower() == "escape" for bind in json.loads(ctl("binds", "-j")))


def begin(ready=lambda: shortcuts() == 2):
    rot("scroll", "--geometry", REGION)
    until(lambda: "capturing" in status(), "no scroll")
    until(ready, "a way to end the scroll is missing")


def ended(what):
    until(lambda: "capturing" not in status() and "assembling" not in status(), what)


def escape():
    before = LOG.read_text()
    subprocess.run(["wtype", "-s", "100", "-k", "Escape"], check=True)
    until(lambda: LOG.read_text() != before, "the user's own shortcut did not run")


def check_escape():
    begin()
    escape()
    ended("Escape did not end the scroll")
    until(lambda: len(recent()) == 1, "Escape discarded the scroll")
    assert recent()[0]["kind"] == "scroll"
    until(lambda: shortcuts() == 1, "Escape stays with rotulus")
    escape()
    # Any other end gives the key back too.
    begin()
    rot("finish")
    ended("finish did not end the scroll")
    until(lambda: shortcuts() == 1, "Escape stays with rotulus after another end")
    # After a kill one press is lost at most.
    begin()
    os.kill(json.loads(status())["pid"], signal.SIGKILL)
    ended("a killed scroll goes on")
    assert shortcuts() == 2
    escape()
    until(lambda: shortcuts() == 1, "a killed scroll keeps Escape")
    rot("config", "set", "scroll.escape", "false")
    begin(lambda: True)
    time.sleep(0.3)
    assert shortcuts() == 1, "scroll.escape = false still takes the key"
    rot("cancel")
    ended("cancel did not end the scroll")
    print("Escape ends a scroll and is free otherwise")


def check_tray():
    tray = subprocess.Popen(["python3", "tests/tray.py"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    hear = lambda: json.loads(tray.stdout.readline())

    def tell(what):
        tray.stdin.write(what + "\n")
        tray.stdin.flush()

    assert hear() == {"ready": True}
    count = len(recent())
    for how in ["click", "Stop scroll", "Discard it"]:
        begin(lambda: True)
        item = hear()
        pixels = bytes.fromhex(item["pixels"])
        assert item["title"] == "Stop scroll" and len(pixels) == item["width"] * item["height"] * 4
        middle = (item["height"] // 2 * item["width"] + item["width"] // 2) * 4
        assert pixels[0] == 0 and pixels[middle : middle + 4] == bytes.fromhex("fff6c177")
        Path("icon.argb").write_bytes(pixels)
        if how == "click":
            tell("click")
        else:
            tell("menu")
            tell(f"choose {hear()['menu'][how]}")
        assert hear() == {"gone": True}
        ended("the tray did not end the scroll")
        count += how != "Discard it"
        until(lambda: len(recent()) == count, f"wrong number of pictures after {how}")
    rot("config", "set", "scroll.tray", "false")
    begin(lambda: True)
    time.sleep(0.3)
    rot("finish")
    ended("finish did not end the scroll")
    tray.kill()
    assert not tray.stdout.read(), "scroll.tray = false still shows an icon"
    print("the tray icon ends or discards a scroll")


def check_toggle():
    piles = lambda: ctl("layers").count(b"namespace: rotulus-shelf,")
    toggle = lambda: subprocess.Popen(["./rotulus", "shelf", "--toggle"])
    until(piles, "no pile")
    kept = len(recent())
    for _ in range(2):
        toggle()
        until(lambda: not piles(), "the pile stays")
        assert len(recent()) == kept
        toggle()
        until(piles, "the pile does not come back")
        time.sleep(0.4)
    # During a scroll its Stop button stays behind.
    rot("scroll", "--geometry", REGION)
    button = lambda: b"namespace: rotulus-scroll-button" in ctl("layers")
    until(button, "no Stop")
    time.sleep(0.4)
    toggle()
    until(lambda: not piles(), "the pile stays during a scroll")
    assert button()
    toggle()
    until(piles, "the pile does not come back during a scroll")
    rot("finish")
    ended("finish did not end the scroll")
    # Hidden for another capture tool, it comes back too.
    rot("shelf", "--hide")
    toggle()
    until(piles, "a hidden pile does not come back")
    print("one key closes and reopens the pile")


LOG.write_text("")
# wtype has a key map of its own, in which only the symbol is Escape.
ctl("eval", "hl.config({input={resolve_binds_by_sym=true}})")
ctl("eval", f"hl.bind('escape', function() hl.exec_cmd('echo pressed >>{LOG.absolute()}') end)")
check_escape()
check_tray()
check_toggle()
