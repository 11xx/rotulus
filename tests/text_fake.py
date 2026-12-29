#!/usr/bin/python3
"""Synthetic text provider used in a disposable data home."""
import hashlib
import json
import os
from pathlib import Path
import struct
import sys
import time

home = Path(os.environ["HOME"])
provider = Path(sys.argv[0]).name
mode = sys.argv[1]
with (home / "calls").open("a") as stream:
    print(provider, mode, file=stream)
if mode in ("status", "enable"):
    assert sys.argv[2] == "text-recognition/1"
    enabled = home / sys.argv[3]
    if mode == "enable":
        if os.getenv("TEXT_LARGE"):
            print(json.dumps(dict(stage="download", done=12000000, total=38962707, license="MIT")), flush=True)
        else:
            print(json.dumps(dict(stage="download", done=42, total=42, license="MIT")), flush=True)
        if os.getenv("TEXT_DELAY"):
            time.sleep(float(os.environ["TEXT_DELAY"]) * .8)
        enabled.touch()
    if os.getenv("TEXT_LIMIT") and sys.argv[3] == "east":
        print(json.dumps(dict(state="ready", languages=["ja"])))
    elif sys.argv[3] == "book" and not enabled.exists():
        print(json.dumps(dict(state="not-enabled", reason="missing")))
    else:
        print(json.dumps(dict(state="ready")))
    sys.exit()

request = json.loads(sys.stdin.readline())
args = request["params"]
image = args["input"]
assert image["path"].endswith(".png")
data = Path(image["path"]).read_bytes()
assert image["media_type"] == "image/png" and image["sha256"] == hashlib.sha256(data).hexdigest()
width, height = struct.unpack(">II", data[16:24])
if os.getenv("TEXT_HANG"):
    (home / "pid").write_text(str(os.getpid()))
    time.sleep(120)
if os.getenv("TEXT_SWAP"):
    fresh = Path(image["path"]).with_name("fresh.png")
    fresh.write_bytes(data)
    fresh.replace(image["path"])
if os.getenv("TEXT_BAD"):
    width += 1
refusal = None
if args["variant"] == "book" and not (home / "book").exists():
    refusal = "not-enabled"
elif os.getenv("TEXT_LIMIT") and args["variant"] == "east" and set(args["languages"]) - {"ja"}:
    refusal = "unsupported-language"
if refusal:
    print(json.dumps(dict(jsonrpc="2.0", id=request["id"],
                          error=dict(code=-32000, message=refusal, data=dict(reason=refusal)))), flush=True)
    sys.exit()
result = dict(schema=request["method"], image=dict(width=width, height=height, sha256=image["sha256"]),
              provider=dict(id=provider, version="1", variant=args["variant"]), requested=args["languages"],
              text="猫\n고양이", warnings=["low-confidence"], extra={"keep": True})
print(json.dumps(dict(jsonrpc="2.0", id=request["id"], result=result)), flush=True)
