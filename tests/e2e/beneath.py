"""Pictures of what overlays lie on. Runs inside the nested compositor only."""

import json
import os
from pathlib import Path
import subprocess
import time

from snip import Pointer
from verify import decode_png_rgba

if os.environ.get("XDG_RUNTIME_DIR") != "/run/nested" or Path.cwd() != Path("/tmp/out"):
    raise RuntimeError("requires the nested Hyprland harness")

SCALE = float(os.environ["NESTED_SCALE"])
WIDTH, HEIGHT = round(1280 / SCALE), round(720 / SCALE)
REGION = "80,40 400x240"
WHOLE = f"0,0 {WIDTH}x{HEIGHT}"


def hypr(*args):
    return subprocess.run(["hyprctl", *args], check=True, capture_output=True, text=True).stdout


def lua(code):
    out = hypr("eval", code)
    assert out.strip() == "ok", (code, out)
    time.sleep(0.3)


def rot(*args):
    return subprocess.run(["./rotulus", *args], check=True, timeout=10, capture_output=True, text=True).stdout


def shot(layers, region=REGION, command="shot"):
    extra = ["--copy", "none"] if command == "snip" else ["-o", f"shot-{time.monotonic_ns()}.png"]
    record = json.loads(rot(command, "--geometry", region, "--layers", layers, "--json", *extra))
    return record["layers"], decode_png_rgba(Path(record["path"]))


def names():
    return [layer["namespace"] for output in json.loads(hypr("layers", "-j")).values()
            for level in output["levels"].values() for layer in level]


def shown(name, there=True):
    end = time.monotonic() + 5
    while (name in names()) != there:
        assert time.monotonic() < end, (name, there, names())
        time.sleep(0.02)
    time.sleep(0.2)


class Overlay:
    """A small bar at the top left corner, or slurp's tint on the whole output."""

    def __init__(self, whole=False):
        self.name = "selection" if whole else "wob"
        if whole:
            self.process = subprocess.Popen(["slurp"], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
        else:
            Path("wob.ini").write_text("anchor = top left\nmargin = 5\nwidth = 120\nheight = 60\ntimeout = 9000\n")
            again = subprocess.Popen(["sh", "-c", "while echo 50; do sleep 2; done"], stdout=subprocess.PIPE)
            self.process = subprocess.Popen(["wob", "-c", "wob.ini"], stdin=again.stdout)
            again.stdout.close()

    def __enter__(self):
        shown(self.name)

    def __exit__(self, *_):
        self.process.kill()
        self.process.wait()
        shown(self.name, False)


class Page:
    def __init__(self):
        self.process = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        assert self.process.stdout.readline().startswith("READY")
        time.sleep(0.4)

    def scroll_to(self, y):
        self.process.stdin.write(f"VIEW 0 {y}\n")
        self.process.stdin.flush()
        assert self.process.stdout.readline()
        time.sleep(0.05)


def check_filled():
    said, clean = shot("include")
    assert said == "included"
    assert shot("exclude") == ("excluded", clean)
    with Overlay(whole=True):
        said, covered = shot("include")
        assert said == "included" and covered != clean, "the overlay did not cover the page"
        for command in ("shot", "snip"):
            assert shot("exclude", command=command) == ("excluded", clean), command
        rot("config", "set", "capture.layers", "exclude")
        record = json.loads(rot("--geometry", REGION, "--json"))
        assert record["layers"] == "excluded" and decode_png_rgba(Path(record["path"])) == clean
        rot("config", "set", "capture.layers", "include")
    print("an overlay on a window stays out of a shot and a snip, to the pixel")


def check_pile():
    """The pile lies on the page from here on, and stays out of either picture."""
    shown("rotulus-shelf")
    _, clean = shot("include", WHOLE)
    assert shot("exclude", WHOLE) == ("excluded", clean)
    shown("rotulus-shelf")
    print("the pile stays out of both kinds of picture")


def scroll(page, layers, cover=False, during=None):
    ready = Path("ready")
    ready.unlink(missing_ok=True)
    page.scroll_to(0)
    out = f"scroll-{time.monotonic_ns()}.png"
    process = subprocess.Popen(["./rotulus", "scroll", "--foreground", "--geometry", REGION, "--layers", layers,
                                "--ready-file", ready, "-o", out, "--json"], stdout=subprocess.PIPE)
    end = time.monotonic() + 10
    while not ready.exists():
        assert process.poll() is None and time.monotonic() < end
        time.sleep(0.02)
    said = ready.read_text().splitlines()
    assert said[0] == "ready"
    status = json.loads(rot("status"))
    for y in range(40, 601, 40):
        page.scroll_to(y)
        if during and y == 320:
            during()
    time.sleep(0.2)
    rot("finish")
    record = json.loads(process.communicate(timeout=10)[0])
    assert process.returncode == 0
    assert said[1] == f"layers={record['layers']}" and status["layers"] == record["layers"], (said, status, record)
    return record["layers"], len(record["gaps"]), decode_png_rgba(Path(out))


def check_scroll(page):
    said, gaps, clean = scroll(page, "include")
    assert (said, gaps) == ("included", 0) and clean[1] == round(240 * SCALE) + 600, (said, gaps, clean[:2])
    with Overlay(whole=True):
        assert scroll(page, "exclude") == ("excluded", 0, clean)
    late = []

    def cover():
        late.append(Overlay())
        late[0].__enter__()

    # The bar reaches into the region, and appears when the scroll is under way.
    assert scroll(page, "exclude", during=cover) == ("excluded", 0, clean)
    late[0].__exit__()
    page.scroll_to(0)
    _, whole = shot("exclude", WHOLE)
    corner = lambda: subprocess.check_output(["grim", "-g", f"{WIDTH-112},{HEIGHT-58} 112x58", "-t", "ppm", "-"])
    rot("shelf", "--hide")
    bare = corner()
    rot("shelf", "--show")
    for layers, inside in [("include", False), ("exclude", True)]:
        rot("scroll", "--geometry", WHOLE, "--layers", layers, "-o", f"whole-{layers}.png")
        time.sleep(0.8)
        assert (corner() != bare) == inside, layers + ": a Stop button on the region, where only windows count"
        rot("finish")
        time.sleep(0.5)
        assert decode_png_rgba(Path(f"whole-{layers}.png")) == whole
    print("a scroll beneath an overlay equals one without it")


def special():
    return json.loads(hypr("monitors", "-j"))[0]["specialWorkspace"]["name"]


def check_unclear():
    """What an overlay lies on is not always known, and then the picture shows the screen and says so."""
    with Overlay():
        lua("hl.dispatch(hl.dsp.window.fullscreen())")
        corner, inside = "0,0 300x200", "200,100 200x150"
        _, screen = shot("include", corner)
        assert shot("exclude", corner) == ("included", screen), "the bar lies on the background here"
        said, clean = shot("exclude", inside)
        assert said == "excluded"
        lua("hl.dispatch(hl.dsp.window.float())")
        lua("hl.dispatch(hl.dsp.window.pin())")
        assert json.loads(hypr("clients", "-j"))[0]["pinned"] is True
        assert shot("exclude", inside)[0] == "included", "a pinned window is not on the workspace"
        lua("hl.dispatch(hl.dsp.window.pin())")
        assert shot("exclude", inside)[0] == "excluded"
        assert not special()
        lua("hl.dispatch(hl.dsp.window.move({ workspace = 'special' }))")
        if not special():
            lua("hl.dispatch(hl.dsp.workspace.toggle_special())")
        assert special()
        assert shot("exclude", inside)[0] == "included", "a special workspace lies on the other"
        lua("hl.dispatch(hl.dsp.window.move({ workspace = '1' }))")
        lua("hl.dispatch(hl.dsp.window.float())")
    corner = "0,0 300x200"
    _, screen = shot("include", corner)
    assert shot("exclude", corner) == ("excluded", screen), "the edge of a window, its border and the background"
    print("the background, a pinned window and a special workspace are told apart")


def check_two_outputs():
    lua("hl.dispatch(hl.dsp.window.fullscreen())")
    hypr("output", "create", "headless", "SECOND")
    lua(f"hl.monitor({{output='SECOND', mode='1280x720@60', position='{WIDTH}x0', scale={SCALE}}})")
    span = f"{WIDTH - 200},40 400x240"
    _, clean = shot("include", span)
    assert shot("exclude", span) == ("excluded", clean)
    with Overlay():
        assert shot("exclude", span) == ("excluded", clean)
    hypr("output", "remove", "SECOND")
    time.sleep(0.4)
    print("a region on two outputs")


def check_private():
    _, page = shot("include")
    lua("hl.window_rule({ match = { title = '.*' }, no_screen_share = true })")
    _, screen = shot("include")
    said, beneath = shot("exclude")
    assert page != screen == beneath, "a window that forbids it is in the picture"
    print("a window that may not be shared is not in either picture")


def check_turned():
    lua(f"hl.monitor({{output='', mode='1280x720@60', position='0x0', scale={SCALE}, transform=1}})")
    _, clean = shot("include")
    with Overlay(whole=True):
        assert shot("exclude") == ("excluded", clean)
    lua(f"hl.monitor({{output='', mode='1280x720@60', position='0x0', scale={SCALE}, transform=0}})")
    print("a turned output gives the same picture")


def main():
    pointer = Pointer()  # slurp shows itself only where there is one
    subprocess.Popen(["swaybg", "-c", "#204060"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    shown("wallpaper")
    page = Page()
    check_filled()
    check_pile()
    check_scroll(page)
    check_turned()
    check_unclear()
    check_two_outputs()
    check_private()
    pointer.sock.close()


if __name__ == "__main__":
    main()
