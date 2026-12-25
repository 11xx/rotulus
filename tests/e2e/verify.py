#!/usr/bin/env python3
"""Verify nested-Hyprland end-to-end capture artifacts and fari compatibility."""
from __future__ import annotations

import json
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, "/home/lobo/code/fari/src")
from fari.region import validate_capture_record  # noqa: E402


def png_size(path: Path) -> tuple[int, int]:
    raw = path.read_bytes()
    assert raw[:8] == b"\x89PNG\r\n\x1a\n", f"not a PNG: {path}"
    w, h = struct.unpack(">II", raw[16:24])
    return w, h


def remap_paths(record: dict, run_dir: Path) -> dict:
    """Map in-sandbox /tmp/out/run paths to host build/e2e/run paths for fari validation."""
    text = json.dumps(record).replace("/tmp/out/run", str(run_dir))
    return json.loads(text)


def load_and_validate(json_path: Path, run_dir: Path) -> dict:
    raw = json.loads(json_path.read_text(encoding="utf-8"))
    remapped = remap_paths(raw, run_dir)
    validated = validate_capture_record(remapped, base_dir=run_dir, check_files=True)
    return validated


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: verify.py ROTULUS_BIN BUILD_E2E_RUN_DIR", file=sys.stderr)
        return 2
    rotulus = Path(sys.argv[1]).resolve()
    run_dir = Path(sys.argv[2]).resolve()

    # 1. Doctor output.
    doctor = (run_dir / "doctor.txt").read_text(encoding="utf-8")
    assert "wayland: ok" in doctor, doctor
    assert "cache: ok" in doctor, doctor
    assert "libjxl (built-in)" in doctor, doctor
    assert "cjxl" not in doctor, doctor

    # 2. Simultaneous shots produced two distinct files.
    s1 = (run_dir / "shot1.out").read_text(encoding="utf-8").strip().replace("/tmp/out/run", str(run_dir))
    s2 = (run_dir / "shot2.out").read_text(encoding="utf-8").strip().replace("/tmp/out/run", str(run_dir))
    assert s1 != s2, f"simultaneous shots collided: {s1}"
    assert png_size(Path(s1)) == (480, 360), png_size(Path(s1))
    assert png_size(Path(s2)) == (480, 360), png_size(Path(s2))

    # 3. Vertical scroll, idle CPU, peak RSS, strips.json.
    metrics = json.loads((run_dir / "metrics.json").read_text(encoding="utf-8"))
    idle_sec = metrics["idle_ticks_1200ms"] / float(metrics["clk_tck"])
    idle_pct = (idle_sec / 1.2) * 100.0
    max_hwm_kb = max(metrics["vertical_hwm_kb"], metrics["sideways_hwm_kb"], metrics["break_hwm_kb"])
    assert idle_pct < 5.0, f"idle CPU too high: {idle_pct:.2f}%"
    assert max_hwm_kb < 100 * 1024, f"peak memory exceeded 100 MB: {max_hwm_kb} kB"

    vert = load_and_validate(run_dir / "vertical.json", run_dir)
    assert vert["format"] == "jxl" and str(vert["path"]).endswith(".jxl"), vert
    assert vert["width"] == 480 and vert["height"] == 1320, vert
    assert vert["unseen"] is False
    assert len(vert["parts"]) == 1 and vert["parts"][0]["height"] == 1320
    assert vert["gaps"] == []
    assert len(vert["strips"]) >= 3
    assert "frames" in vert["capture"] and "attempted_frames" in vert["capture"]
    strips_manifest = json.loads((run_dir / "vert-strips" / "strips.json").read_text(encoding="utf-8"))
    assert strips_manifest["schema"] == "rotulus/strips-1"
    assert len(strips_manifest["strips"]) == len(vert["strips"])

    # 4. Sideways + turn scroll (2D + unseen area).
    side = load_and_validate(run_dir / "sideways.json", run_dir)
    assert side["width"] == 480 + 480, side
    assert side["height"] == 360 + 160, side
    assert side["unseen"] is True, side
    assert side["gaps"] == []

    # 5a. Jump that breaks (with bar) + strips (zero bars) + unmark.
    brk = load_and_validate(run_dir / "broken.json", run_dir)
    assert len(brk["parts"]) == 2, brk
    assert len(brk["gaps"]) == 1, brk
    gap = brk["gaps"][0]
    p0, p1 = brk["parts"][0], brk["parts"][1]
    assert gap["mark_height"] > 0, gap
    assert gap["mark_y"] == p0["y"] + p0["height"], (gap, p0)
    assert gap["after_y"] == p0["y"] + p0["height"] - 1, (gap, p0)
    assert p1["y"] == gap["mark_y"] + gap["mark_height"], (gap, p1)
    assert brk["height"] == p0["height"] + gap["mark_height"] + p1["height"], brk

    assert (run_dir / "unmark.out").read_text(encoding="utf-8").strip() == "removed 1 break mark"
    assert (run_dir / "unmark2.out").read_text(encoding="utf-8").strip() == "removed 0 break marks"
    assert png_size(run_dir / "unmarked.png") == (brk["width"], p0["height"] + p1["height"])

    # Confirm no strip in break-strips contains a bar.
    for strip in brk["strips"]:
        probe_out = run_dir / f"probe-{strip['index']}.png"
        proc = subprocess.run(
            [str(rotulus), "unmark", strip["path"], "-o", str(probe_out)],
            capture_output=True,
            text=True,
            check=True,
        )
        assert proc.stdout.strip() == "removed 0 break marks", proc.stdout
        probe_out.unlink(missing_ok=True)

    # 5b. Jump with --no-marks and 5c. config marks = false.
    for name in ("broken_nomarks.json", "broken_cfg_nomarks.json"):
        nomarks = load_and_validate(run_dir / name, run_dir)
        assert len(nomarks["parts"]) == 2 and len(nomarks["gaps"]) == 1, nomarks
        assert nomarks["gaps"][0]["mark_height"] == 0, nomarks["gaps"][0]
        assert nomarks["height"] == nomarks["parts"][0]["height"] + nomarks["parts"][1]["height"]

    # 6. Late error preservation (output scale change).
    assert metrics["partial_rc"] == 4, f"expected exit 4 for late error, got {metrics['partial_rc']}"
    partial = load_and_validate(run_dir / "partial.json", run_dir)
    assert "error" in partial and partial["error"]["code"] == "unsupported", partial
    assert partial["height"] >= 360, partial
    assert (run_dir / "partial.err").read_text(encoding="utf-8").strip() != ""

    # 7. Output scale=2 produces a double-height break bar (160 px at width 480, scale 2 vs 80 px at scale 1).
    scaled = load_and_validate(run_dir / "scaled_break.json", run_dir)
    assert scaled["width"] == 480 and len(scaled["gaps"]) == 1, scaled
    assert scaled["gaps"][0]["mark_height"] > gap["mark_height"], (scaled["gaps"][0], gap)

    print(
        f"e2e verify: ALL PASSED "
        f"(idle_cpu={idle_pct:.2f}%, peak_hwm={max_hwm_kb / 1024.0:.1f} MiB, "
        f"vert={vert['width']}x{vert['height']}, side={side['width']}x{side['height']}, "
        f"break={brk['width']}x{brk['height']}->unmarked={p0['height'] + p1['height']})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
