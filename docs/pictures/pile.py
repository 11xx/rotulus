"""Unfold the pile on the nested desktop and check the visible controls before publishing."""

import subprocess
import time

from selector import Drag
from snip import recent


def check_picture():
    # Coordinates are logical. Check every physical pixel so thin edges survive inspection.
    pixels = subprocess.check_output(["magick", "pile.png", "-depth", "8", "rgb:-"])
    if len(pixels) != 1800 * 1320 * 3:
        raise SystemExit("Unexpected pile capture size")

    def area(x, y, w, h):
        for row in range(2 * y, 2 * (y + h)):
            start = 3 * (1800 * row + 2 * x)
            for i in range(start, start + 6 * w, 3):
                yield pixels[i : i + 3]

    # Each thumbnail needs both paper and ink, including the top picture of the pile.
    for name, box in [
        ("title", (725, 178, 144, 90)),
        ("upright roll", (725, 295, 92, 90)),
        ("horizontal roll", (725, 413, 144, 90)),
        ("pile", (725, 540, 112, 90)),
    ]:
        paper = sum(r > 215 and g > 195 and b > 150 for r, g, b in area(*box))
        ink = sum(b < r < 160 and g < 150 for r, g, b in area(*box))
        if paper < 20000 or ink < 800:
            raise SystemExit(f"Missing picture in pile capture: {name}")

    for label, box in [
        ("Scroll", (622, 353, 54, 26)),
        ("Copy picture", (586, 355, 22, 22)),
        ("Save", (555, 355, 22, 22)),
        ("Remove", (524, 355, 22, 22)),
        ("Close", (656, 540, 22, 22)),
        ("Settings", (656, 570, 22, 22)),
        ("Drag to take all 3", (553, 610, 115, 22)),
        ("3", (845, 604, 24, 26)),
    ]:
        if sum(r > 215 and g > 215 and b > 200 for r, g, b in area(*box)) < 80:
            raise SystemExit(f"Missing label in pile capture: {label}")

    # The button below the article is as warm as a stripe, with a dark label.
    button = list(area(290, 545, 84, 26))
    if (
        sum(r > 180 and 10 * r > 13 * g and b < 60 for r, g, b in button) < 6000
        or sum(max(p) < 60 for p in button) < 400
    ):
        raise SystemExit("Missing Scroll button in pile capture")

    # The stripes of the other pictures stay closed. Nothing behind them is as warm.
    def warm(box):
        return sum(r > 100 and 10 * r > 13 * g and g > 2 * b for r, g, b in area(*box))

    if warm((520, 293, 200, 96)) < 60000:
        raise SystemExit("The stripe of the upright roll is not open in pile capture")
    for name, y in [("title", 175), ("horizontal roll", 411)]:
        if warm((572, y, 130, 96)) > 4000:
            raise SystemExit(f"The stripe of the {name} is open in pile capture")


if len(recent()) != 3:
    raise SystemExit("Expected exactly three recent snips")
pointer = Drag(2560, 720)
time.sleep(0.3)
pointer.position(2500, 650)
time.sleep(0.3)
pointer.position(2508, 440)
time.sleep(0.5)
subprocess.run(["grim", "-g", "1660,60 900x660", "pile.png"], check=True)
check_picture()
