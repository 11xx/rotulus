"""Exercise the built command with isolated providers and synthetic captures."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import zlib

binary = Path(sys.argv[1]).resolve()
tests = Path(__file__).resolve().parent


def png(value):
    def chunk(name, body):
        return struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 0, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes([0, value]))) + chunk(b"IEND", b""))


def offer(variant, languages, network="none"):
    return dict(method="text-recognition/1", variant=variant, network=network, billing="free",
                inputs=["image/png"], languages=languages, features=[], download_bytes=42, license="MIT")


def run(*args, code=0, **env):
    result = subprocess.run([binary, *args], env=os.environ | env, capture_output=True, text=True, timeout=10)
    assert result.returncode == code, (args, result.returncode, result.stderr)
    assert "runtime error:" not in result.stderr and "Sanitizer" not in result.stderr, result.stderr
    return result


def refused(reason, code, *args, **env):
    """The one record on standard output, and the same message on standard error."""
    result = run("text", *args, "--json", code=code, **env)
    record = json.loads(result.stdout)
    assert result.stdout.count("\n") == 1 and record["schema"] == "rotulus/error-1", record
    assert record["error"]["reason"] == reason and record["error"]["message"] in result.stderr, record
    return record["error"]


def test(home):
    ai = home / "ai"
    cache = home / "cache"
    directory = ai / "providers"
    directory.mkdir(parents=True)
    os.environ.pop("ROTULUS_CONFIG", None)
    os.environ.update(HOME=str(home), XDG_AI_HOME=str(ai), XDG_DATA_HOME=str(home / "data"),
                      XDG_CONFIG_HOME=str(home / "config"), XDG_DATA_DIRS=str(home / "empty"),
                      XDG_CACHE_HOME=str(cache), PATH=str(home), WAYLAND_DISPLAY="offline", LC_ALL="C",
                      XDG_RUNTIME_DIR=str(home / "runtime"))
    (home / "runtime").mkdir(mode=0o700)
    clipboard = home / "wl-copy"
    clipboard.write_text('#!/bin/sh\ntest "$1" = --type && test "$#" = 2 && /usr/bin/cat >"$HOME/clipboard"\n')
    clipboard.chmod(0o700)
    source = home / "input.png"
    source.write_bytes(png(0))
    calls = home / "calls"

    def add(name, offers, program=tests / "text_fake.py", args=()):
        exe = home / name
        shutil.copyfile(program, exe)
        exe.chmod(0o700)
        manifest = dict(schema="provider/1", id=name, name=name.title(), argv=[str(exe), *args], offers=offers)
        (directory / (name + ".json")).write_text(json.dumps(manifest))

    assert run("config", "get", "text.ask_download").stdout == "true\n"
    for key in ("text.languages", "text.provider"):
        assert run("config", "get", key).stdout == "\n"
    run("config", "set", "text.ask_download", "false")
    run("config", "set", "text.languages", "ja,,ko", code=2)
    run("config", "set", "text.provider", "invalid", code=2)
    run("snip", "--lang", "ja", code=2)
    run("snip", "--text", "--copy", "image", code=2)
    run("text", "--enable", "--providers", code=2)
    run("text", "--providers", "--copy", code=2)
    run("text", "--lang", "bad!", source, code=2)
    run("text", "--provider", "bad", source, code=2)
    refused("no-reader", 3, source)
    add("away", [offer("net", ["ja", "ko"], "example.invalid")])
    (directory / "bad.json").write_text("{}")
    assert "no matching" in run("text", source, code=3).stderr
    assert "requires --provider" in run("text", "--enable", "away/net", code=2).stderr
    listing = json.loads(run("text", "--providers", "--json").stdout)
    assert "schema" in listing["refused"][str(directory / "bad.json")]
    assert listing["providers"][0]["offers"][0]["state"] == "unchecked" and listing["selected"] is None
    assert not calls.exists()

    add("local", [offer("book", ["zh", "en"]), offer("east", ["ja", "zh", "en"])])
    report = run("text", "--providers").stdout
    assert all(part in report for part in ("bad.json", "schema", "local/book", "not-enabled", "42 bytes", "MIT"))
    # Without a language or a pin the first reader that is ready answers, and names the one that would come first.
    chosen = run("text", source, "--json")
    answer = json.loads(chosen.stdout)
    assert answer["provider"]["variant"] == "east" and answer["requested"] == ["en"], answer
    assert answer["suggested"] == dict(provider="local", variant="book", download_bytes=42)
    assert "rotulus text --enable local/book downloads it (42 bytes)" not in chosen.stderr
    run("config", "set", "text.ask_download", "true")
    assert "rotulus text --enable local/book downloads it (42 bytes)" in run("text", source).stderr
    assert not (home / "book").exists() and "away" not in calls.read_text()
    for name, languages in (("zh_CN.UTF-8", ["en"]), ("zh", ["en"]), ("ja_JP.UTF-8", ["ja", "en"]), ("en_GB", ["en"]),
                            ("POSIX", ["en"]), ("jam_JM", ["en"]), ("ja@x", ["ja", "en"])):
        asked = json.loads(run("text", source, "--json", LC_ALL=name).stdout)
        assert asked["requested"] == languages, (name, asked["requested"])
    pinned = refused("not-ready", 3, source, "--provider", "local/book")
    assert (pinned["provider"], pinned["variant"], pinned["download_bytes"]) == ("local", "book", 42)
    assert refused("unsupported-language", 3, source, "--lang", "ko,ru")["languages"] == ["ko", "ru"]
    refused("bad-input", 2, tests / "text_fake.py")
    refused("bad-input", 2, home / "absent.png")
    selected = lambda *more: json.loads(run("text", "--providers", "--json", *more).stdout)["selected"]
    assert selected() == dict(provider="local", variant="east") and selected("--provider", "local/book") is None
    run("config", "set", "text.languages", "zh")
    assert selected() == dict(provider="local", variant="east")
    run("config", "set", "text.languages", "")
    assert selected("--provider", "local/east") == dict(provider="local", variant="east")
    ready = json.loads(run("text", source, "--lang", "zh", "--json").stdout)
    assert ready["provider"]["variant"] == "east" and ready["requested"] == ["zh"]
    assert "enable local/book" in run("text", source, "--lang", "zh", "--provider", "local/book", code=3).stderr
    run("config", "set", "text.provider", "local/book")
    assert "enable local/book" in run("text", source, "--lang", "zh", code=3).stderr
    run("config", "set", "text.provider", "")
    add("other", [offer("extra", ["zh", "en"])])
    # A reader that lacks a language it promised is passed over, whoever made it.
    passed = json.loads(run("text", source, "--lang", "zh", "--json", TEXT_LIMIT="1").stdout)
    assert passed["provider"]["id"] == "other" and passed["suggested"]["variant"] == "book"
    (directory / "other.json").unlink()
    enabled = run("text", "--enable").stderr
    assert "42 bytes, MIT" in enabled.splitlines()[0] and "download 42/42" in enabled
    assert "suggested" not in json.loads(run("text", source, "--json").stdout)
    run("config", "set", "text.languages", "zh, ja")
    full = json.loads(run("text", source, "--json").stdout)
    assert full["provider"]["variant"] == "east" and full["requested"] == ["zh", "ja"] and full["extra"]["keep"]
    # A local provider that is ready starts once for a picture, without a separate check.
    calls.write_text("")
    run("text", source)
    assert calls.read_text() == "local serve\n"
    fallback = run("text", source, "--lang", "ZH,ko,en", "--json")
    assert "leaves out ko" in fallback.stderr and json.loads(fallback.stdout)["requested"] == ["ZH", "en"]
    assert "no matching" in run("text", source, "--lang", "ko,ru", code=3).stderr
    # Without a reader for the first language and one for all of them, the first counts.
    assert json.loads(run("text", source, "--lang", "ja,ko", "--json").stdout)["requested"] == ["ja"]

    add("reader", [offer("hangul", ["ko", "en"])])
    assert json.loads(run("text", source, "--lang", "ko", "--json").stdout)["provider"]["id"] == "reader"
    run("config", "set", "text.languages", "ko")
    assert "example.invalid" in run("config", "set", "text.provider", "away/net").stderr
    # A network provider is asked before it gets a picture.
    calls.write_text("")
    assert "example.invalid" in run("text", source).stderr
    assert calls.read_text() == "away status\naway serve\n"
    assert "example.invalid" not in run("text", source, "--provider", "reader/hangul").stderr
    run("config", "set", "text.provider", "")
    assert "example.invalid" in run("text", source, "--provider", "away/net").stderr
    run("config", "set", "text.languages", "")
    run("text", source, "--provider", "local/east", "--lang", "ko", code=3)
    run("text", source, "--provider", "local/east", TEXT_BAD="1", code=4)
    run("text", "last", code=2)
    ident = str(time.time_ns())
    item = cache / "rotulus/recent" / ident
    item.mkdir(mode=0o700)
    picture = item / "rotulus-test.png"
    picture.write_bytes(png(0))
    record = dict(schema="rotulus/item-1", id=ident, created_at=int(time.time()*1000), kind="snip",
                  file=picture.name, path=str(picture), bytes=picture.stat().st_size, format="png",
                  width=1, height=1, digest=hashlib.sha256(picture.read_bytes()).hexdigest())
    (item / "item.json").write_text(json.dumps(record))
    locked = home / "locked"
    locked.mkdir(mode=0o500)
    run("config", "set", "output.directory", str(locked))
    assert "recent save failed" in run("recent", "save", ident, code=2).stderr
    assert not list(locked.iterdir()) and "saved_path" not in json.loads((item / "item.json").read_text())
    original = run("text", "--json")
    assert "low-confidence" in original.stderr and json.loads(original.stdout)["provider"]["variant"] == "book"
    saved, = item.glob("text-*.json")
    before = calls.read_text()
    assert json.loads(saved.read_text()) == json.loads(original.stdout)
    hit = run("text", "--copy", ident)
    assert "low-confidence" in hit.stderr and hit.stdout == "猫\n고양이\n"
    assert (home / "clipboard").read_text() == "猫\n고양이"
    assert run("text", "last", "--json").stdout == original.stdout and before == calls.read_text()
    saved.write_text('{"text":"invalid"}')
    assert run("text", "--json").stdout == original.stdout and before != calls.read_text()
    picture.write_bytes(png(1))
    fresh = json.loads(run("text", "--json").stdout)
    assert fresh["image"]["sha256"] != record["digest"]
    assert json.loads(run("text", "--json", "--lang", "zh").stdout)["requested"] == ["zh"]
    assert json.loads(run("text", "--json", "--provider", "local/east").stdout)["provider"]["variant"] == "east"
    assert len(list(item.glob("text-*.json"))) == 4
    # The first choice declines after the picture was replaced, and the second one has a kept answer.
    run("text", "--lang", "zh,en", "--provider", "local/east")
    (home / "book").unlink()
    swapped = run("text", "--lang", "zh,en", TEXT_SWAP="1", code=4)
    assert "changed while" in swapped.stderr and not swapped.stdout
    (home / "book").touch()
    for mode in ("id", "crash", "twice", "progress", "flood", "utf8"):
        add("hostile", [offer("bad", [])], tests.parent / "providers/tests/hostile.py", [mode])
        assert not run("text", source, "--provider", "hostile/bad", code=4).stdout
        refused("failed", 4, source, "--provider", "hostile/bad")
    for sig in (signal.SIGINT, signal.SIGTERM):
        cancel(home, source, sig)
    works = clipboard.read_text()
    clipboard.write_text('#!/bin/sh\necho $$ >"$HOME/pid"\nexec /usr/bin/sleep 120\n')
    cancel(home, source, signal.SIGTERM, ["--copy"], {}, "猫\n고양이\n")
    clipboard.write_text(works)
    assert "changed while" in run("text", source, "--provider", "local/book", TEXT_SWAP="1", code=4).stderr
    jpeg_xl(home, ident)

    sizes = [(0, "0 bytes"), (999, "999 bytes"), (1000, "1 kB"), (38962707, "39 MB"),
             (2100000000, "2 GB"), (2**63 - 1, "9223372037 GB")]
    add("sizes", [offer(f"v{i}", []) | dict(download_bytes=size) for i, (size, _) in enumerate(sizes)])
    plain = [line for line in run("text", "--providers").stdout.splitlines() if "sizes/v" in line]
    providers = json.loads(run("text", "--providers", "--json").stdout)["providers"]
    rows = next(p["offers"] for p in providers if p["id"] == "sizes")
    for i, (size, label) in enumerate(sizes):
        assert f", {label}, MIT," in plain[i] and rows[i]["download_bytes"] == size
    enabled = run("text", "--enable", "sizes/v3", TEXT_LARGE="1").stderr
    assert "39 MB, MIT" in enabled.splitlines()[0] and "download 12 of 39 MB (MIT)" in enabled
    (directory / "sizes.json").unlink()


def jpeg_xl(home, ident):
    """The reader gets a PNG that is gone afterwards, and the answer names the file that was given."""
    page = home / "page.jxl"
    run("recent", "save", ident, "-o", page)
    data = page.read_bytes()
    assert data[:2] == b"\xff\x0a" or data[4:8] == b"JXL "
    answer = json.loads(run("text", page, "--json", "--provider", "local/book").stdout)
    assert answer["image"] == dict(sha256=hashlib.sha256(data).hexdigest(), width=1, height=1), answer["image"]
    runtime = home / "runtime"
    assert not list(runtime.iterdir())
    cancel(home, page, signal.SIGTERM)
    assert not list(runtime.iterdir())
    runtime.rmdir()
    assert run("text", page).stdout and not list((home / "cache/rotulus").glob("rotulus-text-*"))
    page.write_bytes(data[: len(data) // 2])
    refused("bad-input", 2, page)


def cancel(home, source, sig, more=(), env=dict(TEXT_HANG="1"), text=""):
    pid_file = home / "pid"
    pid_file.unlink(missing_ok=True)
    proc = subprocess.Popen([binary, "text", source, "--provider", "local/book", *more], env=os.environ | env,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        for _ in range(500):
            if pid_file.exists() and pid_file.stat().st_size:
                break
            assert proc.poll() is None
            time.sleep(.01)
        pid = int(pid_file.read_text())
        proc.send_signal(sig)
        out, err = proc.communicate(timeout=3)
        assert proc.returncode == 130 and out.decode() in ("", text) and (more or not err), (proc.returncode, out, err)
        for _ in range(100):
            stat = Path(f"/proc/{pid}/stat")
            try:
                state = stat.read_text().split()[2]
            except (FileNotFoundError, ProcessLookupError):
                return
            if state == "Z":
                return
            time.sleep(.01)
        raise AssertionError("provider still running")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()


with tempfile.TemporaryDirectory(dir=binary.parent) as temp:
    test(Path(temp))
print("text command checks passed")
