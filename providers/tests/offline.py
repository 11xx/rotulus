import copy
import hashlib
import json
import os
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
    directory = ai / "providers"
    directory.mkdir(parents=True)
    os.environ.update(HOME=str(home), XDG_AI_HOME=str(ai), XDG_DATA_HOME=str(data),
                      XDG_DATA_DIRS=str(home / "empty"), TMPDIR=str(home))
    exe = home / "example"
    program(exe, contract.split("```python\n")[1].split("```")[0])
    example["argv"] = [str(exe)]
    jsonschema.validate(example, manifest)
    file = directory / "example.json"
    write(file, example)
    run("provider-check", file)
    bad = home / "bad"
    program(bad, Path("tests/hostile.py").read_text())
    remote = copy.deepcopy(example)
    remote["argv"] = [str(bad), "crash"]
    remote["id"] = "remote"
    remote["offers"][0]["network"] = "test.invalid"
    write(directory / "a.json", remote)
    for key, val in (("argv", ["relative"]), ("schema", "provider/2"), ("billing", "paid")):
        broken = copy.deepcopy(example)
        broken["id"] = "bad-" + key
        (broken if key != "billing" else broken["offers"][0])[key] = val
        write(directory / (key + ".json"), broken)
    write(directory / "unsafe.json", dict(example, id="unsafe"))
    (directory / "unsafe.json").chmod(0o666)
    shadow = data / "ai/providers"
    shadow.mkdir(parents=True)
    write(shadow / "example.json", dict(remote, id="example"))
    run("test_client")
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
            assert "ja" not in m["offers"][0]["languages"] and "ja" in m["offers"][1]["languages"]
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

    image = home / "test.png"
    image.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 32, 16, 8, 0, 0, 0, 0))
                      + chunk(b"IDAT", zlib.compress(bytes(33 * 16))) + chunk(b"IEND", b""))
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
    assert result["text"] == "猫 cat" and result["used"] == ["ja", "en"]
    word, other, line = result["spans"]
    assert word["range"] == [0, 3] and word["confidence"] == .9
    assert other["range"] == [4, 7] and other["confidence"] == .75
    assert line["range"] == [0, 7] and line["polygon"] == [[2, 2], [17, 2], [17, 12], [2, 12]]
    missing = run("test_tesseract", "enable", method, "system",
                  env=os.environ | {"NO_PACKS": "1"}, capture_output=True)
    assert "tesseract-data" in json.loads(missing.stdout)["reason"]
    params.update(variant="tiny", languages=["en"], require=[])
    assert invoke("test_ppocr")["error"]["data"]["reason"] == "not-enabled"
    assert not (data / "rotulus").exists()
    lines = run("test_ppocr", "enable", method, "tiny", capture_output=True).stdout.splitlines()
    assert json.loads(lines[0])["license"] == "MIT" and json.loads(lines[-1])["state"] == "not-enabled"
    assert [p.name for p in (data / "rotulus/text").iterdir()] == [".lock"]


with tempfile.TemporaryDirectory(dir=out) as folder:
    test(Path(folder))
