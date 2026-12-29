import copy
import grp
import hashlib
import json
import os
import pwd
from pathlib import Path
import struct
import subprocess
import zlib
import sys
import tempfile

import jsonschema

out = Path(sys.argv[1]).resolve()
method = "text-recognition/1"
contract = Path("CONTRACT.md").read_text()
example = json.loads(contract.split("```json\n")[1].split("\n")[0])
manifest = json.loads(Path("provider.schema.json").read_text())
wire = json.loads(Path("text-recognition.schema.json").read_text())
for schema in (manifest, wire):
    jsonschema.Draft202012Validator.check_schema(schema)
for line in contract.splitlines():
    if line.startswith('{"jsonrpc"'):
        jsonschema.validate(json.loads(line), wire)


def write(path, obj):
    path.write_text(json.dumps(obj))
    path.chmod(0o600)


def program(path, text):
    path.write_text(text)
    path.chmod(0o700)


def run(name, *args, **kw):
    return subprocess.run([out / name, *args], check=True, timeout=30, **kw)


def test(home):
    ai = home / "ai"
    data = home / "data"
    data.mkdir(mode=0o700)
    directory = ai / "providers"
    ai.mkdir()
    (home / "actual").mkdir()
    directory.symlink_to("../actual")
    os.environ.update(HOME=str(home), XDG_AI_HOME=str(ai), XDG_DATA_HOME=str(data),
                      XDG_DATA_DIRS=str(home / "empty"), TMPDIR=str(home))
    exe = home / "example"
    program(exe, contract.split("```python\n")[1].split("```")[0])
    example["argv"] = [str(exe)]
    jsonschema.validate(example, manifest)
    file = directory / "example.json"
    write(file, example)
    run("provider-check", file)
    for mask in (0, 0o077):
        prefix = home / str(mask)
        subprocess.run(["make", "manifests", f"OUT={out}", f"PREFIX={prefix}"], umask=mask,
                       env=os.environ | {"MAKEFLAGS": "", "MFLAGS": ""}, check=True, capture_output=True)
        installed = prefix / "share/ai/providers"
        assert installed.stat().st_mode & 0o777 == 0o755
        for tool in ("ppocr", "tesseract"):
            assert (installed / f"{tool}.json").stat().st_mode & 0o777 == 0o644

    bad = home / "bad"
    program(bad, Path("tests/hostile.py").read_text())

    def refused(path, reason):
        result = subprocess.run([out / "provider-check", path], text=True, capture_output=True, timeout=10)
        assert result.returncode == 1 and reason in result.stderr, (reason, result.stderr)

    offer = example["offers"][0]
    speech = dict(offer, method="text-to-speech/1", inputs=["text/plain"])
    paid = dict(offer, billing="paid", variant="paid", languages=["ja"])
    mixed = dict(example, offers=[speech, paid, offer])
    jsonschema.validate(mixed, manifest)
    linked = home / "linked"
    linked.symlink_to(exe.name)
    for argv in ([str(linked)], ["/usr/bin/python3", str(exe)]):
        write(file, dict(mixed, argv=argv))
        run("provider-check", file)
    sensitive = home / "sensitive"
    program(sensitive, exe.read_text().replace("def read(q):", 'check(sys.argv[0].endswith("/alias"))\n\ndef read(q):'))
    alias = home / "alias"
    alias.symlink_to(sensitive)
    write(file, dict(mixed, argv=[str(alias)]))
    run("provider-check", file)
    real = home / "real"
    file.rename(real)
    file.symlink_to("../real")
    run("provider-check", file)
    real.chmod(0o666)
    refused(file, "writable by others")
    real.chmod(0o600)
    unsafe = home / "unsafe"
    unsafe.mkdir()
    unsafe.chmod(0o777)
    (unsafe / "link").symlink_to(exe)
    scratch = home / "test-manifest"
    circle = home / "circle"
    circle.symlink_to(circle.name)
    write(scratch, dict(example, argv=[str(circle)]))
    refused(scratch, "loops")
    write(scratch, dict(example, argv=[str(unsafe / "link")]))
    refused(scratch, "writable by others")
    write(scratch, dict(example, argv=[str(linked)]))
    exe.chmod(0o777)
    refused(scratch, "writable by others")
    exe.chmod(0o755)
    write(scratch, dict(example, offers=[offer, offer]))
    refused(scratch, "duplicates method")
    write(scratch, dict(example, offers=[speech, paid]))
    refused(scratch, "No ready free")
    write(scratch, dict(example, argv=[str(bad), "id"]))
    refused(scratch, "plain text failed (wrong response id")
    group = home / "group"
    write(group, example)
    group.chmod(0o660)
    broken = directory / "broken.json"
    write(broken, dict(example, offers=[offer, dict(speech, languages=None)]))
    refused(broken, "offers[1].languages")
    remote = copy.deepcopy(mixed)
    remote["argv"] = [str(bad), "crash"]
    remote["id"] = "remote"
    for item in remote["offers"]:
        item["network"] = "test.invalid"
    write(directory / "a.json", remote)
    for key, val in (("argv", ["relative"]), ("schema", "provider/2"), ("billing", 1)):
        broken = copy.deepcopy(example)
        broken["id"] = "bad-" + key
        (broken if key != "billing" else broken["offers"][0])[key] = val
        write(directory / (key + ".json"), broken)
    write(directory / "unsafe.json", dict(example, id="unsafe"))
    (directory / "unsafe.json").chmod(0o666)
    shadow = data / "ai/providers"
    shadow.mkdir(parents=True)
    write(shadow / "example.json", dict(remote, id="example"))
    run("test_client", group, directory / "broken.json")
    for name in ["ppocr", "tesseract"]:
        binary = out / name
        m = json.loads(run(name, "--manifest", binary, capture_output=True).stdout)
        jsonschema.validate(m, manifest)
        variant = m["offers"][0]["variant"]
        state = json.loads(run(name, "status", method, variant, capture_output=True).stdout)
        if name == "tesseract":
            if state["state"] == "ready":
                path = home / "test.json"
                write(path, m)
                run("provider-check", path)
        else:
            assert state["state"] == "not-enabled"
            assert "ja" in m["offers"][0]["languages"] and "ja" not in m["offers"][1]["languages"]
            invalid = home / "broken.png"
            invalid.write_bytes(b"invalid")
            params = dict(variant="tiny", input=dict(path=str(invalid), media_type="image/png",
                          sha256=hashlib.sha256(invalid.read_bytes()).hexdigest()), languages=[], require=[])
            lines = []
            for patch in (dict(languages=["ja"]), dict(require=["ruby"]), dict(extra=True), {}):
                lines.append(json.dumps(dict(jsonrpc="2.0", id=str(len(lines)), method=method, params=params | patch)))
            responses = run(name, "serve", input="\n".join(lines)+"\n", text=True, capture_output=True).stdout
            for line, expected in zip(responses.splitlines(), ["unsupported-language", "unsupported-requirement",
                                                              "bad-request", "unsupported-input"], strict=True):
                obj = json.loads(line)
                jsonschema.validate(obj, wire)
                assert obj["error"]["data"]["reason"] == expected
            assert not (data / "rotulus").exists()


    def chunk(name, data):
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))

    def gray(path, width, rows, height=0):
        data = b"".join(b"\0" + row for row in rows)
        path.write_bytes(b"\x89PNG\r\n\x1a\n"
                         + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height or len(rows), 8, 0, 0, 0, 0))
                         + chunk(b"IDAT", zlib.compress(data)) + chunk(b"IEND", b""))
        return hashlib.sha256(path.read_bytes()).hexdigest()

    image = home / "test.png"
    gray(image, 32, [bytes(32)] * 16)
    params = dict(variant="system", input=dict(path=str(image), media_type="image/png",
                  sha256=hashlib.sha256(image.read_bytes()).hexdigest()),
                  languages=["ja", "en"], require=["word-polygons", "line-polygons", "scores"])
    def invoke(name):
        packet = dict(jsonrpc="2.0", method=method, params=params, id="1")
        response = run(name, "serve", text=True, input=json.dumps(packet)+"\n", capture_output=True).stdout
        obj = json.loads(response.splitlines()[-1])
        jsonschema.validate(obj, wire)
        return obj

    result = invoke("test_tesseract")["result"]
    assert result["text"] == "猫 cat\n今日は。 a 가 나" and result["used"] == ["ja", "en"]
    word, other, line = result["spans"][:3]
    raw = result["text"].encode()
    texts = [raw[slice(*span["range"])].decode() for span in result["spans"][3:]]
    assert texts == ["今日", "は", "。", "a", "가", "나", "今日は。 a 가 나"], texts
    assert word["range"] == [0, 3] and word["confidence"] == .9
    assert other["range"] == [4, 7] and other["confidence"] == .75
    assert line["range"] == [0, 7] and line["polygon"] == [[2, 2], [17, 2], [17, 12], [2, 12]]
    # A long page is read in pieces. Whatever lies at a cut is read once and in its place, with room around it or not.
    for gap in (9, 0):
        bars, rows, y = [], [], 0
        while y < 12000:
            shade = 20 + len(bars) * 37 % 200
            bar = [b"\xff" * 4 + bytes([shade]) * 24 + b"\xff" * 4] * 21
            bars.append((f"b{shade}", y))
            rows += bar + [b"\xff" * 32] * gap
            y += 21 + gap
        params["input"].update(path=str(image), sha256=gray(image, 32, rows))
        found = invoke("test_tesseract")["result"]
        assert found["text"].split("\n") == [word for word, _ in bars], gap
        words = [span["polygon"] for span in found["spans"] if span["kind"] == "word"]
        assert words == [[[4, y], [28, y], [28, y + 21], [4, y + 21]] for _, y in bars], gap
    # A page whose rows end early is refused, not read in part.
    params["input"]["sha256"] = gray(image, 32, rows, 13000)
    assert invoke("test_tesseract")["error"]["data"]["reason"] == "unsupported-input"
    params["input"]["sha256"] = gray(image, 32, [bytes(32)] * 16)
    missing = run("test_tesseract", "enable", method, "system",
                  env=os.environ | {"NO_PACKS": "1"}, capture_output=True)
    assert "tesseract-data" in json.loads(missing.stdout)["reason"]
    params.update(variant="tiny", languages=["en"], require=[])
    assert invoke("test_ppocr")["error"]["data"]["reason"] == "not-enabled"
    assert not (data / "rotulus").exists()
    data.chmod(0o777)
    denied = run("test_ppocr", "enable", method, "tiny", capture_output=True)
    assert json.loads(denied.stdout)["reason"] == "storage"
    user = pwd.getpwuid(os.getuid())
    private = (user.pw_gid == data.stat().st_gid == os.getgid()
               and not set(grp.getgrgid(user.pw_gid).gr_mem) - {user.pw_name}
               and not any(p.pw_gid == user.pw_gid and p.pw_uid != user.pw_uid for p in pwd.getpwall()))
    data.chmod(0o770 if private else 0o700)
    lines = run("test_ppocr", "enable", method, "tiny", capture_output=True).stdout.splitlines()
    assert json.loads(lines[0])["license"] == "MIT" and json.loads(lines[-1])["state"] == "not-enabled"
    assert [p.name for p in (data / "rotulus/text").iterdir()] == [".lock"]


def optional_build():
    env = os.environ | {"PKG_CONFIG_LIBDIR": "/nonexistent", "PKG_CONFIG_PATH": "",
                        "ROTULUS_PROVIDERS_REQUIRED": "0", "MAKEFLAGS": "", "MFLAGS": ""}
    command = ["make", "-C", "..", "providers"]
    skip = subprocess.run(command, env=env, text=True, capture_output=True, check=True)
    assert skip.stderr.count("Skipping providers") == 1 and "jansson libarchive openssl" in skip.stderr
    required = subprocess.run(command, env=env | {"ROTULUS_PROVIDERS_REQUIRED": "1"}, capture_output=True)
    assert required.returncode and b"jansson libarchive openssl" in required.stderr
    plan = subprocess.run(["make", "-n", "-C", "..", "all", "check", "install"], env=env,
                          text=True, capture_output=True, check=True)
    assert "Skipping providers" in plan.stdout and "-C providers" not in plan.stdout


optional_build()
with tempfile.TemporaryDirectory(dir=out) as folder:
    test(Path(folder))
