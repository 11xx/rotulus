"""Synthetic shelf captures and transfers inside the isolated Hyprland harness."""

import hashlib
import json
import os
from pathlib import Path
import re
import signal
import shutil
import subprocess
import time
from urllib.parse import unquote, urlparse

from selector import Drag, SCALE, ctl
from snip import recent, rot
from verify import decode_png_rgba, expected_doc_row_rgba

W, H = int(1280 / SCALE), int(720 / SCALE)
CORNER = f"{W-320},{H-320} 320x320"
ELSEWHERE = "40,40 320x320"
SHOTS = Path(f"shots-{SCALE}")
SHOTS.mkdir(exist_ok=True)


def until(test, what, seconds=3):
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
    data = pixels_in(f"{width-38},{height-144} 12x12")
    return sum(r < 40 and 100 < g < 170 and b > 220 for r, g, b in zip(data[::3], data[1::3], data[2::3])) > 15


def shot(name):
    subprocess.check_call(["grim", SHOTS / (name + ".png")])


def snip(geometry):
    return json.loads(rot("snip", "--json", "--geometry", geometry))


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
    if single:
        move(p, W - 112, H - 222)
    p.event(2, 272, 1)
    time.sleep(0.08)
    move(p, W - 128, H - 222 if single else H - 80)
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
    shot("collapsed")
    move(p, W - 100, H - 80)
    time.sleep(0.3)
    shot("expanded")
    drag(p, True, items)
    drag(p, False, items)
    assert all(item["keep_until"] > time.time() * 1000 + 290000 for item in recent())
    move(p, W - 100, H - 80)
    click(p, W - 168, H - 136)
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


def wait_label(text):
    labels = Path("labels")
    until(lambda: labels.exists() and text in labels.read_text().splitlines(), f"missing label {text}")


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
        move(p, W - 100, H - 80)
        wait_label("Copy picture")
        assert "Scroll" not in Path("labels").read_text().splitlines()
        assert b"namespace: rotulus-scroll-button" not in ctl("layers")
        assert recent() == [item]
        refused = subprocess.run(
            ["./rotulus", "scroll", "--replaces", "last", "--duration", "0.1"], capture_output=True
        )
        assert refused.returncode == 2 and b"--replaces" in refused.stderr
        click(p, W - 168, H - 136)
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
    move(p, W - 100, H - 80)
    move(p, W - 112, H - 222)
    click(p, W - 410, H - 222)
    assert subprocess.check_output(["wl-paste", "-n", "-t", "image/png"]) == Path(source["path"]).read_bytes()
    wait_label("Copied")
    shot("picture-copied")
    locked = Path.home() / "locked"
    locked.mkdir(mode=0o500)
    rot("config", "set", "output.directory", str(locked))
    click(p, W - 322, H - 222)
    wait_label("Could not save")
    shot("save-failed")
    assert "saved_path" not in recent()[0] and not list(locked.iterdir())
    rot("config", "set", "output.directory", "")
    click(p, W - 322, H - 222)
    wait_label("Saved")
    shot("saved")
    until(lambda: recent()[0].get("saved_path"), "save from card")
    assert Path(recent()[0]["saved_path"]).exists()
    wait_label("Save")
    store = Path(source["path"]).parent.parent
    store.chmod(0o500)
    try:
        click(p, W - 410, H - 222)
        wait_label("Could not copy")
        shot("copy-failed")
        click(p, W - 248, H - 222)
        wait_label("Could not remove")
        shot("remove-failed")
    finally:
        store.chmod(0o700)
    click(p, W - 248, H - 222)
    until(lambda: not pid(), "remove from card")
    del os.environ["CHECK_LABELS"]
    assert not recent()
    print("copy picture, save and remove from card passed")


def check_text(p):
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
    snip(ELSEWHERE)
    until(badge, "pile for text")
    move(p, W - 100, H - 80)
    until(lambda: calls.exists() and "status" in calls.read_text(), "checking provider")
    time.sleep(0.3)
    shot("download-disabled")
    click(p, W - 584, H - 222)
    assert not (home / "book").exists() and "enable" not in calls.read_text()
    clear()
    rot("config", "set", "text.ask_download", "true")
    for change in [dict(download_bytes=38962708), dict(license="BSD-2-Clause")]:
        Path("labels").unlink(missing_ok=True)
        snip(ELSEWHERE)
        until(badge, "pile for changed offer")
        move(p, W - 100, H - 80)
        wait_label("39 MB, MIT")
        (directory / "local.json").write_text(json.dumps(manifest | dict(offers=[offer | change])))
        click(p, W - 584, H - 222)
        wait_label("Try again")
        assert "enable" not in calls.read_text()
        clear()
        (directory / "local.json").write_text(json.dumps(manifest))
    snip(ELSEWHERE)
    until(badge, "pile for download")
    move(p, W - 100, H - 80)
    time.sleep(0.5)
    wait_label("39 MB, MIT")
    shot("download-offer")
    click(p, W - 584, H - 222)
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
    move(p, W - 100, H - 80)
    time.sleep(0.5)
    shot("text-ready")
    subprocess.run(["wl-copy", "other"], check=True)
    click(p, W - 584, H - 222)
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

    visible = area()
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
    assert area() == background
    rot("finish")
    until(lambda: recent()[0]["kind"] == "scroll", "scroll publication")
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


def check_pixels(p, client):
    move(p, 50, 60)
    side = int(320 * SCALE)
    rows = [expected_doc_row_rgba(1280 - side, y, side) for y in range(720 - side, 720 + 128)]
    expected = b"".join(rows[:side])
    source = snip(CORNER)
    reference = Path(source["path"]).read_bytes()
    assert decode_png_rgba(Path(source["path"])) == (side, side, expected)
    for _ in range(20):
        until(badge, "pile before snip")
        assert Path(snip(CORNER)["path"]).read_bytes() == reference
    assert Path(rot("shot", "--geometry", CORNER, "--format", "png")).read_bytes() == reference
    print("20 overlapping snips and shot pixel exact")
    # These regions stop just short of hiding the pile, where a tilted card or its shadow would show.
    beside = [f"{W-291},{H-200} 100x200", f"{W-191},{H-262} 191x100", f"{W-240},{H-9} 240x9"]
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
    print("Snips beside the tilted pile pixel exact")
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


def check_failure():
    snip(ELSEWHERE)
    owner = until(pid, "shelf for timeout")
    until(badge, "pile before stall")
    os.kill(owner, signal.SIGSTOP)
    start = time.monotonic()
    snip(ELSEWHERE)
    stalled = (time.monotonic() - start) * 1000
    waited = int(Path("wait").read_text()) / 1e6
    assert 140 <= waited <= 153, waited
    assert stalled < 260, stalled
    start = time.monotonic()
    app = subprocess.Popen(
        ["./rotulus", "shot", "--geometry", ELSEWHERE, "--format", "png"], stdout=subprocess.PIPE
    )
    time.sleep(0.03)
    os.kill(owner, signal.SIGKILL)
    assert app.wait(timeout=2) == 0
    killed = (time.monotonic() - start) * 1000
    assert killed < 150, killed
    print(
        f"shelf wait {waited:.2f} ms, whole command with stopped shelf {stalled:.1f} ms, killed in flight {killed:.1f} ms"
    )
    clear()


def check_idle():
    owner = until(pid, "shelf for idle")
    time.sleep(0.8)
    proc = Path(f"/proc/{owner}")
    before = sum(map(int, (proc / "stat").read_text().split()[13:15]))
    usage = (proc / "smaps_rollup").read_text()
    rss = re.search(r"Rss:\s+(\d+)", usage)[1]
    private = sum(int(i) for i in re.findall(r"Private_(?:Dirty|Clean):\s+(\d+)", usage))
    switches = lambda: int(re.search(r"\nvoluntary_ctxt_switches:\s+(\d+)", (proc / "status").read_text())[1])
    first = switches()
    time.sleep(1)
    after = sum(map(int, (proc / "stat").read_text().split()[13:15]))
    print(
        f"RSS {rss} KiB private {private} KiB, idle {after-before} ticks, {switches()-first} voluntary switches/s"
    )
    assert before == after and switches() == first


def check_selection(p):
    width, height = p.desktop
    move(p, 50, 50)
    for x in (40, 180, 320):
        snip(f"{x},40 284x180")
    until(lambda: badge(width, height), "pile for selection")
    move(p, width - 100, height - 80)
    time.sleep(0.4)

    # Fractional scaling blends a thin blue edge with the paper behind it.
    def blue_pixels(data):
        return sum(b > 200 and b - r > 130 for r, b in zip(data[::3], data[2::3]))

    # Include the turned corners and the pixels immediately outside the card.
    newest = f"{width-200},{height-278} 176x112"
    middle = f"{width-200},{height-392} 176x112"
    move(p, width - 112, height - 222)
    assert blue_pixels(pixels_in(newest)) > 100

    def settled():
        frame = pixels_in(middle)
        time.sleep(0.1)
        return frame if pixels_in(middle) == frame else None

    fresh = until(settled, "card did not settle after expansion")
    assert not blue_pixels(fresh)
    move(p, width - 112, height - 336)
    assert blue_pixels(pixels_in(middle)) > 100
    remaining = blue_pixels(pixels_in(newest))
    assert not remaining, f"{remaining} selection-blue pixels on the unselected newest card"
    move(p, width - 112, height - 222)
    assert blue_pixels(pixels_in(newest)) > 100
    assert pixels_in(middle) == fresh, "selection left pixels around the unselected middle card"
    clear()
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
    if SCALE == 2:
        client.communicate(b"QUIT\n", timeout=3)
        return
    timings = []
    for i in range(5):
        clear()
        Path("drawn").unlink(missing_ok=True)
        app = subprocess.Popen(["./rotulus", "snip"], stdout=subprocess.PIPE)
        wait_for_selector(app, b"rotulus-select")
        start = p.drag()
        assert app.wait(timeout=4) == 0
        until(lambda: Path("drawn").exists() and Path("drawn").stat().st_size, "thumbnail")
        timings.append(round((int(Path("drawn").read_text().splitlines()[0]) - start) / 1e6, 1))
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


def main():
    clear()
    assert rot("config", "get", "shelf.enabled") == "true"
    assert rot("config", "get", "shelf.corner") == "bottom-right"
    for key in ["corner", "enabled"]:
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
        snip("40,40 200x120")
        until(badge, "double scale")
        move(p, W - 100, H - 80)
        time.sleep(0.5)
        shot("expanded")
        assert b"640 290" in ctl("layers")
        clear()
        client.communicate(b"QUIT\n", timeout=3)
        print("double-scale pile and expansion passed")
        check_large(p)
        return
    check_drag(p)
    check_plain_shot(p)
    check_card_actions(p)
    check_button(p)
    check_pixels(p, client)
    check_failure()
    check_text(p)
    client.communicate(b"QUIT\n", timeout=3)
    check_large(p)


if __name__ == "__main__":
    main()
