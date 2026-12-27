"""Drive slurp and verify publication inside the nested compositor only."""

import ctypes
import hashlib
import json
import os
from pathlib import Path
import select
import socket
import statistics
import struct
import subprocess
import time

from verify import decode_png_rgba, verify_rect_pixels

if os.environ.get("XDG_RUNTIME_DIR") != "/run/nested" or Path.cwd() != Path("/tmp/out"):
    raise RuntimeError("requires the nested Hyprland harness")

REGION = "160,120 480x360"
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


def select_snip(pointer, *, cancel=False, box=False, quick=False):
    args = ["./rotulus", "snip", "--copy", "none", "--json"]
    if box:
        args += ["--boxes", "-"]
    p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    if box:
        p.stdin.write((REGION + " synthetic window\n").encode())
    p.stdin.close()
    for _ in range(150):
        if b"namespace: selection" in subprocess.check_output(["hyprctl", "layers"]):
            break
        assert p.poll() is None
        time.sleep(0.01)
    else:
        raise AssertionError(subprocess.check_output(["hyprctl", "layers"]))
    if cancel:
        subprocess.run(["wtype", "-k", "Escape"], check=True)
        assert p.wait(timeout=4) == 130
        return
    libc = ctypes.CDLL(None)
    fd = libc.inotify_init1(os.O_CLOEXEC)
    assert fd >= 0 and libc.inotify_add_watch(fd, bytes(STORE), 0x80) >= 0  # IN_MOVED_TO
    start = pointer.drag(box=box, quick=quick)
    assert select.select([fd], [], [], 5)[0], ("no publication", p.poll())
    elapsed_ms = (time.monotonic_ns() - start) / 1e6
    event = os.read(fd, 4096)
    os.close(fd)
    assert p.wait(timeout=4) == 0
    item = json.load(p.stdout)
    assert item["id"].encode() in event
    return item, elapsed_ms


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
    failed = subprocess.run(
        [
            "./rotulus",
            "scroll",
            "--replaces",
            "last",
            "--duration",
            "0.1",
            "--result-json",
            "permanent.png/bad.json",
        ],
        capture_output=True,
    )
    assert failed.returncode == 2 and recent() == [original]
    print("snip: cancelled scroll and finalization failure retain original")


def main():
    rot("recent", "clear")
    client = subprocess.Popen(["./scroll_client"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    assert client.stdout.readline().startswith("READY")
    pointer = Pointer()
    time.sleep(0.25)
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
    for animations, quick in ((False, False), (True, False), (True, True)):
        setting = "true" if animations else "false"
        subprocess.run(["hyprctl", "eval", "hl.config({animations={enabled=" + setting + "}})"], check=True)
        times = []
        for _ in range(20):
            item, elapsed = select_snip(pointer, quick=quick)
            assert item["geometry"] == REGION, item["geometry"]
            assert Path(item["path"]).read_bytes() == reference, "slurp contaminated selection"
            times.append(elapsed)
        print(
            f"snip: animations={animations} quick={quick} 20/20 pixel exact, release to publication (ms) median={statistics.median(times):.2f}"
            f" p95={sorted(times)[18]:.2f} min={min(times):.2f} max={max(times):.2f}"
        )
    item, _ = select_snip(pointer, box=True)
    assert Path(item["path"]).read_bytes() == reference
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
    client.stdin.write("QUIT\n")
    client.stdin.flush()
    assert client.wait(timeout=3) == 0
    print("snip: unmoved and moved replacement passed")


if __name__ == "__main__":
    main()
