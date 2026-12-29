"""Exercise the actions of other programs with synthetic pictures."""
import hashlib
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time

binary = Path(sys.argv[1]).resolve()

PROGRAM = """#!/usr/bin/python3 -I
import json, os, sys, time
from pathlib import Path
how, home = sys.argv[1], Path(sys.argv[2])
report = dict(argv=sys.argv[1:], cwd=os.getcwd(), env=dict(os.environ), leader=os.getsid(0) == os.getpid(),
              files=[os.readlink(f"/proc/self/fd/{n}") for n in range(3)],
              more=[n for n in range(3, 64) if Path(f"/proc/self/fd/{n}").exists()],
              ignored=[line.split()[1] for line in open("/proc/self/status") if line.startswith("SigIgn")], pid=os.getpid(),
              picture=Path(sys.argv[-1]).read_bytes().hex())
(home / "report.tmp").write_text(json.dumps(report))
(home / "report.tmp").rename(home / "report")
if how == "stay":
    time.sleep(30)
sys.exit(how == "fail")
"""


def run(*args, code=0):
    result = subprocess.run([binary, *args], capture_output=True, text=True, timeout=10)
    assert result.returncode == code, (args, result.returncode, result.stderr)
    assert "runtime error:" not in result.stderr and "Sanitizer" not in result.stderr, result.stderr
    return result


def item(cache, ident, content):
    folder = cache / "rotulus/recent" / ident
    folder.mkdir(parents=True)
    for made in (folder, folder.parent, folder.parent.parent):
        made.chmod(0o700)
    (folder / "rotulus-test.png").write_bytes(content)
    record = dict(schema="rotulus/item-1", id=ident, kind="snip", created_at=int(time.time() * 1000),
                  file="rotulus-test.png", path=str(folder / "rotulus-test.png"), format="png", bytes=len(content),
                  width=1, height=1, digest=hashlib.sha256(content).hexdigest())
    (folder / "item.json").write_text(json.dumps(record))
    return folder


def test(home):
    data, cache, program = home / "data", home / "cache", home / "program"
    folder = data / "rotulus/actions"
    folder.mkdir(parents=True)
    os.environ.pop("ROTULUS_CONFIG", None)
    os.environ.update(HOME=str(home), XDG_DATA_HOME=str(data), XDG_DATA_DIRS=str(home / "empty"),
                      XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(cache), KEPT="as it was",
                      WAYLAND_DISPLAY="offline")
    program.write_text(PROGRAM)
    program.chmod(0o700)

    def add(ident, *args, **more):
        manifest = dict(schema="rotulus/action-1", id=ident, name=ident.title(), program="test",
                        argv=[str(program), *args, str(home)]) | more
        (folder / f"{ident}.json").write_text(json.dumps(manifest))

    assert json.loads(run("actions", "--json").stdout) == dict(schema="rotulus/actions-1", actions=[], refused={})
    for ident, how in (("well", "end"), ("bad", "fail"), ("long", "stay")):
        add(ident, how, icon="sound")
    add("gone", "end", argv=[str(home / "missing")])
    run("config", "set", "actions.enabled", "nothing, long, bad, well")
    listing = json.loads(run("actions", "--json").stdout)
    assert {a["id"]: (a["enabled"], a["shown"]) for a in listing["actions"]} == dict(
        well=(True, False), bad=(True, True), long=(True, True)), listing
    assert listing["actions"][0] == dict(id="bad", name="Bad", program="test", file=str(folder / "bad.json"),
                                         enabled=True, shown=True)
    assert list(listing["refused"]) == [str(folder / "gone.json")]
    assert "refused" in run("actions").stdout and "well\tWell\ttest\ton\n" in run("actions").stdout
    run("config", "set", "actions.enabled", "")

    for wrong in (("run",), ("walk", "well"), ("run", "gone"), ("run", "well"), ("run", "well", "123"), ("run", "../x")):
        run("actions", *wrong, code=2)
    assert not (home / "report").exists()

    now = time.time_ns()
    older, newer = item(cache, str(now), b"older"), item(cache, str(now + 1), b"newer")

    def report():
        value = json.loads((home / "report").read_text())
        (home / "report").unlink()
        return value

    # A program that is off can still be started by name.
    run("actions", "run", "well")
    told = report()
    assert told["argv"] == ["end", str(home), str(newer / "rotulus-test.png")] and bytes.fromhex(told["picture"]) == b"newer"
    assert told["cwd"] == "/" and told["leader"] and told["files"] == ["/dev/null"] * 3 and not told["more"], told
    # Python ignores SIGPIPE and SIGXFSZ on its own.
    assert int(told["ignored"][0], 16) & ~(1 << signal.SIGPIPE - 1 | 1 << signal.SIGXFSZ - 1) == 0, told
    ignored = {"_", "SHLVL", "PWD", "OLDPWD", "LC_CTYPE"}
    assert {k: v for k, v in told["env"].items() if k not in ignored} == {
        k: v for k, v in os.environ.items() if k not in ignored}
    record = json.loads((newer / "item.json").read_text())
    assert 290000 < record["keep_until"] - time.time() * 1000 <= 300000
    assert "keep_until" not in json.loads((older / "item.json").read_text())

    assert "Bad failed" in run("actions", "run", "bad", older.name, code=1).stderr
    assert bytes.fromhex(report()["picture"]) == b"older"
    began = time.monotonic()
    run("actions", "run", "long", "last")
    assert 1.9 < time.monotonic() - began < 6
    os.kill(report()["pid"], signal.SIGTERM)


with tempfile.TemporaryDirectory(dir=binary.parent) as temporary:
    test(Path(temporary))
print("test_actions: OK")
