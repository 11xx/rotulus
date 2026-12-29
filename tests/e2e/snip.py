"""Drive slurp and verify publication inside the nested compositor only."""

import ctypes
import hashlib
import json
import os
from pathlib import Path
import select
import signal
import socket
import statistics
import struct
import subprocess
import sys
import threading
import time
import tempfile

from verify import decode_png_rgba, verify_rect_pixels

if os.environ.get("XDG_RUNTIME_DIR") != "/run/nested" or Path.cwd() != Path("/tmp/out"):
    raise RuntimeError("requires the nested Hyprland harness")

REGION = "160,120 480x360"
# Beside other runs the machine is busy, and how long something took says nothing.
TIMED = not Path("beside-others").exists()
STORE = Path(os.environ["XDG_CACHE_HOME"]) / "rotulus/recent"


class Pointer:
    """A private Wayland connection with just a registry and a wlr virtual pointer."""

    def __init__(self):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.settimeout(3)
        self.sock.connect("/run/nested/" + os.environ["WAYLAND_DISPLAY"])
        self.send(1, 1, 2)  # wl_display.get_registry
        self.send(1, 0, 3)  # wl_display.sync
        stream = self.sock.makefile("rb")
        manager = None
        while True:
            obj, op, size = struct.unpack("IHH", stream.read(8))
            payload = stream.read(size - 8)
            if obj == 3:
                break
            if obj == 2 and op == 0:
                name, length = struct.unpack_from("II", payload)
                if payload[8 : 8 + length] == b"zwlr_virtual_pointer_manager_v1\0":
                    manager = name
        assert manager, "virtual pointer protocol unavailable"
        interface = b"zwlr_virtual_pointer_manager_v1\0"
        bind = (
            struct.pack("II", manager, len(interface)) + interface.ljust(32, b"\0") + struct.pack("II", 1, 4)
        )
        self.sock.sendall(struct.pack("IHH", 2, 0, 8 + len(bind)) + bind)
        self.send(4, 0, 0, 5)  # create_virtual_pointer, default seat

    def send(self, obj, opcode, *values):
        self.sock.sendall(struct.pack("IHH" + "I" * len(values), obj, opcode, 8 + 4 * len(values), *values))

    def event(self, opcode, *values):
        self.send(5, opcode, int(time.monotonic() * 1000) & 0xFFFFFFFF, *values)
        self.send(5, 4)  # frame

    def drag(self, *, box=False, quick=False):
        self.event(1, 180 if box else 160, 140 if box else 120, 1280, 720)
        time.sleep(0.03)
        self.event(2, 272, 1)
        time.sleep(0.03)
        if not box:
            self.event(1, 639, 479, 1280, 720)
            if not quick:
                time.sleep(0.04)
        release = time.monotonic_ns()
        self.event(2, 272, 0)
        return release


def rot(*args):
    return subprocess.check_output(["./rotulus", *args], timeout=8, text=True).strip()


def recent():
    return json.loads(rot("recent", "list", "--json"))


def wait_for_selector(p, namespace):
    for _ in range(150):
        if b"namespace: " + namespace in subprocess.check_output(["hyprctl", "layers"]):
            break
        assert p.poll() is None
        time.sleep(0.01)
    else:
        raise AssertionError(subprocess.check_output(["hyprctl", "layers"]))


def freeze(compositor, after):
    time.sleep(after)
    os.kill(compositor, signal.SIGSTOP)
    time.sleep(0.16)
    os.kill(compositor, signal.SIGCONT)


def select_snip(pointer, *, cancel=False, box=False, quick=False, namespace=b"selection", freeze_after=None):
    args = ["./rotulus", "snip", "--copy", "none", "--json"]
    if box:
        args += ["--boxes", "-"]
    p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    if box:
        p.stdin.write((REGION + " synthetic window\n").encode())
    if freeze_after is None:  # else the input stays open, as a launcher may leave it
        p.stdin.close()
    wait_for_selector(p, namespace)
    if cancel:
        # The seat has no keyboard until wtype adds one, so let the client bind it before the press.
        subprocess.run(["wtype", "-s", "100", "-k", "Escape"], check=True)
        assert p.wait(timeout=4) == 130
        return
    libc = ctypes.CDLL(None)
    fd = libc.inotify_init1(os.O_CLOEXEC)
    assert fd >= 0 and libc.inotify_add_watch(fd, bytes(STORE), 0x80) >= 0  # IN_MOVED_TO
    start = pointer.drag(box=box, quick=quick)
    if freeze_after is not None:
        freeze(int(subprocess.check_output(["pgrep", "-ox", "Hyprland"])), freeze_after)
    assert select.select([fd], [], [], 5)[0], ("no publication", p.poll())
    elapsed_ms = (time.monotonic_ns() - start) / 1e6
    event = os.read(fd, 4096)
    os.close(fd)
    assert p.wait(timeout=4) == 0
    item = json.load(p.stdout)
    assert item["id"].encode() in event
    return item, elapsed_ms


def check_default(pointer):
    display = Path(os.environ["XDG_RUNTIME_DIR"]) / os.environ["WAYLAND_DISPLAY"]
    assert display.parent == Path("/run/nested") and display.is_socket() and "WAYLAND_SOCKET" not in os.environ
    assert "DBUS_SESSION_BUS_ADDRESS" not in os.environ
    subprocess.run(["wl-copy", "--type", "text/plain"], input=b"nested clipboard", check=True)

    def untouched():
        assert subprocess.check_output(["wl-paste", "-n"]) == b"nested clipboard"

    untouched()
    assert rot("config", "get", "capture.copy") == "auto"
    assert rot("config", "get", "capture.notify") == "false"
    rot("config", "set", "capture.copy", "auto")
    rot("config", "set", "capture.notify", "false")
    assert rot("config", "get", "capture.copy") == "auto"
    assert rot("config", "get", "capture.notify") == "false"
    session = Path("/run/nested/rotulus")
    session.mkdir(mode=0o700, exist_ok=True)
    stale = dict(schema="rotulus/session-1", pid=os.getpid(), phase="assembling", starttime=0)
    (session / "session.json").write_text(json.dumps(stale))
    app = subprocess.Popen(["./rotulus"], stdout=subprocess.PIPE, text=True)
    wait_for_selector(app, b"selection")
    pointer.drag()
    path, _ = app.communicate(timeout=4)
    assert app.returncode == 0 and not (session / "session.json").exists()
    (first,) = recent()
    assert first["path"] == path.strip() and first["geometry"] == REGION
    reference = Path(first["path"]).read_bytes()
    untouched()
    plain = json.loads(rot("shot", "--geometry", REGION, "--json", "--save", "--format", "png"))
    assert plain["scrollable"] is False and Path(plain["saved_path"]).read_bytes() == reference
    assert Path(plain["path"]).read_bytes() == reference
    untouched()
    desktop = json.loads(rot("--screen", "--save", "--json"))
    assert (desktop["width"], desktop["height"]) == (1280, 720)
    assert Path(desktop["saved_path"]).is_file()
    untouched()
    rot("config", "set", "shelf.enabled", "false")
    assert Path(rot("--geometry", REGION)).read_bytes() == reference
    assert subprocess.check_output(["wl-paste", "-n", "-t", "image/png"]) == reference
    rot("config", "set", "shelf.enabled", "true")
    rot("config", "set", "capture.copy", "image")
    assert rot("config", "get", "capture.copy") == "image"
    subprocess.run(["wl-copy", "--type", "text/plain"], input=b"nested clipboard", check=True)
    rot("--geometry", REGION, "--copy", "auto")
    untouched()
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as helpers:
        notify = Path(helpers) / "notify-send"
        notify.write_text('#!/bin/sh\necho "$@" > notification\n')
        notify.chmod(0o700)
        missing = subprocess.run(
            ["./rotulus", "--geometry", REGION, "--notify", "--copy", "image"],
            env=dict(os.environ, PATH=helpers), capture_output=True, check=True,
        )
        assert b"wl-copy not found" in missing.stderr
        end = time.monotonic() + 3
        while not (sent := Path("notification")).exists() or not sent.read_text():
            assert time.monotonic() < end, "no notification"
            time.sleep(0.01)
        assert sent.read_text().strip() == "--app-name=rotulus Picture captured"
        Path("notification").unlink()
        untouched()
    rot("recent", "clear")
    print("bare selection, stale session, plain shot, save and automatic clipboard passed")


def check_scroll_key(pointer):
    def start(*extra):
        ready = Path("ready")
        ready.unlink(missing_ok=True)
        p = subprocess.Popen(
            ["./rotulus", "scroll", "--geometry", REGION, "--foreground", "--no-overlay",
             "--ready-file", str(ready), *extra],
            stdout=subprocess.PIPE,
        )
        for _ in range(150):
            if ready.exists():
                return p
            assert p.poll() is None
            time.sleep(0.02)
        raise AssertionError("scroll did not start")

    scroll = subprocess.Popen(["./rotulus", "scroll", "--foreground"])
    wait_for_selector(scroll, b"selection")
    assert rot() == "" and scroll.wait(timeout=4) == 130 and not recent()
    scroll = start()
    separate = json.loads(rot("--geometry", REGION, "--json"))
    assert recent() == [separate] and scroll.poll() is None
    assert rot() == "" and scroll.wait(timeout=4) == 0
    result, original = recent()
    assert result["kind"] == "scroll" and original == separate
    rot("recent", "clear")
    private = start("--no-session")
    app = subprocess.Popen(["./rotulus"], stdout=subprocess.PIPE)
    wait_for_selector(app, b"selection")
    pointer.drag()
    assert app.wait(timeout=4) == 0 and private.poll() is None
    private.terminate()
    assert private.wait(timeout=4) == 130 and len(recent()) == 1
    rot("recent", "clear")
    print("bare key cancels selection, finishes a global scroll and leaves a private scroll alone")


def check_recent(reference):
    assert rot("config", "get", "snip.copy") == "image"
    rot("config", "set", "output.format", "jxl")
    saved = json.loads(rot("snip", "--geometry", REGION, "--copy", "none", "--save", "--json"))
    assert Path(saved["saved_path"]).suffix == ".jxl" and Path(saved["saved_path"]).is_file()
    assert rot("recent", "path", "last") == saved["path"]
    assert json.loads(rot("recent", "path", "last", "--json")) == saved
    assert json.loads(rot("recent", "copy", "last", "--json")) == saved
    assert subprocess.check_output(["wl-paste", "-n", "-t", "image/png"]) == reference
    metadata = Path(saved["path"]).parent / "item.json"
    refused = subprocess.run(["./rotulus", "recent", "save", "last", "-o", metadata], capture_output=True)
    assert refused.returncode == 2 and json.loads(metadata.read_text()) == saved
    permanent = json.loads(rot("recent", "save", "last", "-o", "permanent.png", "--json"))
    assert Path(permanent["saved_path"]).read_bytes() == reference
    held = json.loads(rot("recent", "protect", "last", "--json"))
    assert 0 < held["keep_until"] - int(time.time() * 1000) <= 300000
    rot("recent", "remove", held["id"])
    assert Path(held["path"]).is_file() and held["id"] not in [i["id"] for i in recent()]
    missing = subprocess.run(
        ["./rotulus", "snip", "--geometry", REGION],
        env=dict(os.environ, PATH="/nonexistent"),
        capture_output=True,
        text=True,
        check=True,
    )
    assert "wl-copy not found" in missing.stderr and Path(missing.stdout.strip()).read_bytes() == reference
    rot("recent", "clear")
    assert not recent() and Path(permanent["saved_path"]).is_file()
    print("snip: settings, save, copy, missing helper and late open passed")


def check_abort(original):
    ready = Path("ready")
    p = subprocess.Popen(
        ["./rotulus", "scroll", "--replaces", "last", "--foreground", "--ready-file", str(ready)]
    )
    for _ in range(100):
        if ready.exists():
            break
        assert p.poll() is None
        time.sleep(0.02)
    assert ready.exists()
    p.terminate()
    assert p.wait(timeout=3) == 130 and recent() == [original]
    for permanent in (False, True):
        args = [
            "./rotulus",
            "scroll",
            "--replaces",
            "last",
            "--duration",
            "0.1",
            "--json",
            "--result-json",
            "permanent.png/bad.json",
        ]
        if permanent:
            args.extend(["-o", "preserved.png", "--format", "png"])
        failed = subprocess.run(args, capture_output=True)
        assert failed.returncode == 4 and b"result JSON" in failed.stderr
        record = json.loads(failed.stdout)
        assert "result JSON" in record["error"]["message"] and Path(record["path"]).is_file()
        assert Path(record["path"]).read_bytes() == Path(original["path"]).read_bytes()
        saved = recent()
        assert original in saved and all("replaces" not in item for item in saved)
        assert len(saved) == 2 and saved[0]["kind"] == "scroll"
        assert saved[0]["path"] != record["path"] if permanent else saved[0]["path"] == record["path"]
        assert Path(saved[0]["path"]).read_bytes() == Path(original["path"]).read_bytes()
        rot("recent", "remove", saved[0]["id"])
    print("snip: cancellation and result failures preserve original and finished pictures")


def check_damage(reference):
    for damage in ("empty", "broken", "absent", "missing", "unreadable", "sequence", "future", "stray"):
        rot("recent", "clear")
        item = json.loads(rot("snip", "--geometry", REGION, "--copy", "none", "--json"))
        path = Path(item["path"])
        record = path.parent / "item.json"
        if damage == "empty":
            record.write_text("{}")
        elif damage == "broken":
            record.write_text("{")
        elif damage == "absent":
            record.unlink()
        elif damage == "missing":
            path.unlink()
        elif damage == "unreadable":
            path.chmod(0)
        elif damage == "sequence":
            (STORE / ".sequence").write_bytes(b"bad")
        elif damage == "future":
            # A running shelf reads the store, so replace the record in one step as rotulus does.
            staged = path.parent / ".item-future"
            staged.write_text('{"schema":"rotulus/item-2"}')
            staged.replace(record)
        else:
            stray = STORE / ".pending-9999999999999999999"
            stray.write_text("stray")
        proc = subprocess.run(
            ["./rotulus", "snip", "--geometry", REGION, "--copy", "none", "--json"],
            capture_output=True,
            check=True,
        )
        new = json.loads(proc.stdout)
        if damage == "stray":
            assert b"warning" in proc.stderr
            stray.unlink()
        assert Path(new["path"]).read_bytes() == reference
        expected = [new, item] if damage in ("sequence", "stray") else [new]
        assert recent() == expected, damage
        if damage == "future":
            assert path.exists() and json.loads(record.read_text()) == {"schema": "rotulus/item-2"}
            path.unlink()
            record.unlink()
            path.parent.rmdir()
        elif len(expected) == 1:
            assert not path.parent.exists()
    print("snip: damaged entries, sequence recovery, stray warning and future schema passed")


def check_fallback(reference):
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as tmp:
        home = Path(tmp)
        (home / "rotulus").mkdir()
        (home / "rotulus/recent").symlink_to(home)
        env = dict(os.environ, HOME=tmp, XDG_CACHE_HOME=tmp)
        for op in ("snip", "scroll"):
            extra = (
                ["--copy", "none"]
                if op == "snip"
                else ["--duration", "0.1", "--result-json", str(home / "result.json")]
            )
            proc = subprocess.run(
                ["./rotulus", op, "--geometry", REGION, "--json", *extra], env=env, capture_output=True
            )
            assert proc.returncode == 4 and b"permanent picture" in proc.stderr, proc.stderr
            record = json.loads(proc.stdout)
            path = Path(record["path"])
            assert path.parent == home / "Pictures/Screenshots" and path.read_bytes() == reference
            assert "recent store" in record["error"]["message"]
            if op == "snip":
                assert record["id"] is None and record["saved_path"] == str(path)
            else:
                assert record == json.loads((home / "result.json").read_text())
        config = home / "typo.toml"
        config.write_text("[snip]\ncpoy='image'\n[other]\nfuture=1\n")
        for args in (["get", "snip.copy"], ["set", "snip.copy", "none"]):
            proc = subprocess.run(
                ["./rotulus", "config", "--config", config, *args], capture_output=True, check=True
            )
            for key in (b"snip.cpoy", b"other.future"):
                assert proc.stderr.count(key) == 1, proc.stderr
    print("snip: permanent fallbacks and unknown key warnings passed")


def check_motion(client, pointer):
    stop = threading.Event()
    views = []

    def move():
        while not stop.is_set():
            y = 16 * (1 + len(views) % 30)
            client.stdin.write(f"VIEW 0 {y}\n")
            client.stdin.flush()
            assert client.stdout.readline()
            views.append(y)

    worker = threading.Thread(target=move)
    worker.start()
    times = []
    try:
        for _ in range(5):
            start = len(views)
            item, elapsed = select_snip(pointer)
            assert len(views) - start >= 10 and 950 <= elapsed and (elapsed < 1500 or not TIMED), (len(views) - start, elapsed)
            assert Path(item["path"]).is_file()
            times.append(round(elapsed, 2))
    finally:
        stop.set()
        worker.join(timeout=3)
    assert not worker.is_alive()
    print("snip: continuous redraw 5/5 release to publication ms", times)


def check_every_way(pointer, reference):
    """No way to select with slurp keeps its tint, waits less for a compositor that stood still, or sits out a cancel."""
    compositor = int(subprocess.check_output(["pgrep", "-ox", "Hyprland"]))
    for args in (
        ["snip", "--copy", "none"],
        ["shot", "--format", "png", "-o", "way.png"],
        ["scroll", "--duration", "0.1", "--no-overlay", "--format", "png", "-o", "way.png"],
    ):
        for freeze_ms, cancel in ((0, False), (1250, False), (100, True)):
            app = subprocess.Popen(["./rotulus", *args, "--json"], stdout=subprocess.PIPE)
            wait_for_selector(app, b"selection")
            pointer.drag(quick=True)
            if freeze_ms:
                time.sleep(0.09)
                os.kill(compositor, signal.SIGSTOP)
                try:
                    if cancel:
                        time.sleep(0.1)
                        app.terminate()
                        assert app.wait(timeout=2) == 130, (args, "a cancel waited for the compositor")
                    else:
                        time.sleep(freeze_ms / 1000)
                finally:
                    os.kill(compositor, signal.SIGCONT)
            out, _ = app.communicate(timeout=5)
            if not cancel:
                assert app.returncode == 0, (args, freeze_ms, app.returncode)
                assert Path(json.loads(out)["path"]).read_bytes() == reference, (args, freeze_ms, "slurp in the picture")
            time.sleep(0.5)
    print("snip: slurp left no trace in a snip, shot or scroll, with a pause of 1.25 s and a cancel in one")


ROUNDS = 5


def check_ways(pointer, reference):
    """Selects with and without animations, and with a compositor that stops during the fade."""
    for animations, quick in ((False, False), (True, False), (True, True)):
        setting = "true" if animations else "false"
        subprocess.run(["hyprctl", "eval", "hl.config({animations={enabled=" + setting + "}})"], check=True)
        times = []
        for _ in range(ROUNDS):
            item, elapsed = select_snip(pointer, quick=quick)
            assert item["geometry"] == REGION, item["geometry"]
            assert Path(item["path"]).read_bytes() == reference, "slurp contaminated selection"
            times.append(elapsed)
        print(
            f"snip: animations={animations} quick={quick} {ROUNDS}/{ROUNDS} pixel exact, release to publication (ms) median={statistics.median(times):.2f}"
            f" min={min(times):.2f} max={max(times):.2f}"
        )
    for step in range(1, 7):
        item, _ = select_snip(pointer, quick=True, freeze_after=0.04 * step)
        assert Path(item["path"]).read_bytes() == reference, "a frozen compositor left slurp in the picture"
    print("snip: compositor frozen for 160 ms during the fade 6/6 pixel exact")
    check_every_way(pointer, reference)
    item, _ = select_snip(pointer, box=True)
    assert Path(item["path"]).read_bytes() == reference


def main():
    rot("recent", "clear")
    client = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    assert client.stdout.readline().startswith("READY")
    pointer = Pointer()
    time.sleep(0.25)
    check_default(pointer)
    check_scroll_key(pointer)
    first = json.loads(rot("snip", "--geometry", REGION, "--json"))
    path = Path(first["path"])
    assert first["schema"] == "rotulus/item-1" and first["geometry"] == REGION
    assert first == json.loads((path.parent / "item.json").read_text())
    reference = path.read_bytes()
    assert first["bytes"] == len(reference) and first["digest"] == hashlib.sha256(reference).hexdigest()
    assert subprocess.check_output(["wl-paste", "-n", "-t", "image/png"]) == reference
    w, h, rgba = decode_png_rgba(path)
    assert (w, h) == (480, 360)
    verify_rect_pixels("geometry", rgba, w, 0, 0, w, h, 160, 120)
    print("snip: geometry and clipboard after exit passed")
    if sys.argv[1:] == ["ways"]:
        check_ways(pointer, reference)
        return
    subprocess.run(["hyprctl", "eval", "hl.config({animations={enabled=false}})"], check=True)
    before = recent()
    select_snip(pointer, cancel=True)
    assert before == recent()
    first = rot("snip", "--screen", "--copy", "none")
    monitor = json.loads(subprocess.check_output(["hyprctl", "-j", "monitors"]))[0]["name"]
    assert Path(rot("snip", "--monitor", monitor, "--copy", "none")).read_bytes() == Path(first).read_bytes()
    rot("snip", "--geometry", REGION)
    newer = rot("snip", "--geometry", "200,200 160x160")
    assert subprocess.check_output(["wl-paste", "-n", "-t", "image/png"]) == Path(newer).read_bytes()
    pair = [
        subprocess.Popen(["./rotulus", "snip", "--geometry", region, "--json"], stdout=subprocess.PIPE)
        for region in ("0,0 1280x720", "100,100 60x60")
    ]
    results = [json.loads(p.communicate(timeout=8)[0]) for p in pair]
    assert all(p.returncode == 0 for p in pair)
    newest = max(results, key=lambda record: record["id"])
    assert subprocess.check_output(["wl-paste", "-n", "-t", "image/png"]) == Path(newest["path"]).read_bytes()
    print("snip: boxes, cancel, screen, monitor and sequential and concurrent clipboard passed")
    check_damage(reference)
    check_fallback(reference)
    check_recent(reference)
    original = json.loads(rot("snip", "--geometry", REGION, "--json", "--copy", "path"))
    assert subprocess.check_output(["wl-paste", "-n"]).decode() == original["path"]
    check_abort(original)
    rot("scroll", "--replaces", "last", "--duration", "0.1")
    items = recent()
    assert len(items) == 1 and items[0]["kind"] == "scroll" and items[0]["replaces"] == original["id"]
    assert Path(items[0]["path"]).read_bytes() == reference
    original = json.loads(rot("snip", "--geometry", REGION, "--json", "--copy", "none"))
    client.stdin.write("VIEW 0 80\n")
    client.stdin.flush()
    assert client.stdout.readline()
    time.sleep(0.1)
    rot("scroll", "--replaces", original["id"], "--duration", "0.1")
    items = recent()
    assert len(items) == 3 and items[1] == original and "replaces" not in items[0]
    assert Path(items[0]["path"]).read_bytes() != reference
    result = json.loads(rot("scroll", "--geometry", REGION, "--duration", "0.1", "--json"))
    assert result["format"] == "png" and result["path"] == rot("recent", "path", "last")
    before = recent()
    rot("scroll", "--duration", "0.1", "--geometry", REGION, "-o", "explicit.png")
    assert Path("explicit.png").is_file() and recent() == before
    check_motion(client, pointer)
    client.stdin.write("QUIT\n")
    client.stdin.flush()
    assert client.wait(timeout=3) == 0
    print("snip: unmoved and moved replacement passed")


if __name__ == "__main__":
    main()
