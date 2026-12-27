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
        ("title", (720, 170, 136, 80)),
        ("upright roll", (744, 280, 88, 88)),
        ("horizontal roll", (716, 395, 145, 82)),
        ("pile", (734, 530, 112, 85)),
    ]:
        paper = sum(r > 215 and g > 195 and b > 150 for r, g, b in area(*box))
        ink = sum(b < r < 160 and g < 150 for r, g, b in area(*box))
        if paper < 20000 or ink < 800:
            raise SystemExit(f"Missing picture in pile capture: {name}")

    for label, box in [
        ("Scroll", (375, 310, 50, 28)),
        ("Copy picture", (437, 310, 110, 28)),
        ("Save", (552, 310, 53, 28)),
        ("Remove", (612, 310, 70, 28)),
        ("Scroll beside the snip", (317, 546, 55, 25)),
        ("Drag the pile", (495, 575, 200, 22)),
    ]:
        if sum(r > 185 and g > 185 and b > 220 for r, g, b in area(*box)) < 80:
            raise SystemExit(f"Missing label in pile capture: {label}")

    def blue_pixels(box):
        return sum(r < 40 and 100 < g < 170 and b > 220 for r, g, b in area(*box))

    for name, box in [("badge", (852, 508, 32, 32)), ("selection", (734, 280, 10, 85))]:
        if blue_pixels(box) < 400:
            raise SystemExit(f"Missing blue {name} in pile capture")

    for name, y in [("title", 210), ("horizontal roll", 438)]:
        count = blue_pixels((700, y - 56, 176, 112))
        if count:
            raise SystemExit(f"Unselected {name} card has {count} selection-blue pixels")


if len(recent()) != 3:
    raise SystemExit("Expected exactly three recent snips")
pointer = Drag(2560, 720)
time.sleep(0.3)
pointer.position(2460, 640)
time.sleep(0.3)
pointer.position(2481, 412)
time.sleep(0.3)
subprocess.run(["grim", "-g", "1660,60 900x660", "pile.png"], check=True)
check_picture()
