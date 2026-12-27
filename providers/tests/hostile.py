#!/usr/bin/python3
import json
import os
import sys
import time

mode = sys.argv[1]
if sys.argv[-1] != "serve":
    if sys.argv[2] == "enable":
        print('{"stage":"download","done":0,"total":1,"license":"MIT"}')
    print('{"state":"ready"}')
    sys.exit()
if mode == "crash":
    os._exit(42)
q = json.loads(sys.stdin.readline())
if mode in ("load", "slow"):
    for stage in ("loading", "recognizing"):
        print(json.dumps(dict(jsonrpc="2.0", method="progress", params=dict(id=q["id"], stage=stage))), flush=True)
        if stage == "loading" or mode == "slow":
            time.sleep(.55)
    print(json.dumps(dict(jsonrpc="2.0", id=q["id"], error=dict(code=-32602, message="done"))))
elif mode == "other":
    print(json.dumps(dict(jsonrpc="2.0", id=q["id"], result=q["method"])))
elif mode == "hang":
    time.sleep(120)
elif mode == "flood":
    sys.stdout.buffer.write(b"x" * 9000000)
elif mode == "utf8":
    sys.stdout.buffer.write(b'{"id":"\xff"}\n')
elif mode == "progress":
    for _ in range(5000):
        print('{"jsonrpc":"2.0","method":"progress","params":{"id":"1","stage":"loading"}}')
else:
    response = dict(jsonrpc="2.0", id="wrong" if mode == "id" else q["id"],
                    error=dict(code=-32602, message="bad request"))
    if mode == "both":
        response["result"] = {}
    os.write(1, (json.dumps(response) + "\n").encode() * (2 if mode == "twice" else 1))
