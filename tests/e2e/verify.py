#!/usr/bin/env python3
"""Verify nested-Hyprland end-to-end capture artifacts, pixels, and optional fari compatibility."""
from __future__ import annotations

import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path
from typing import Callable


def discover_fari_validator() -> Callable[..., dict] | None:
    candidates: list[Path] = []
    env_src = os.environ.get("FARI_SRC", "").strip()
    if env_src:
        candidates.append(Path(env_src))
    sibling = Path(__file__).resolve().parents[3] / "fari" / "src"
    if sibling.is_dir():
        candidates.append(sibling)
    for path in candidates:
        s = str(path)
        if s not in sys.path:
            sys.path.insert(0, s)
    try:
        from fari.region import validate_capture_record  # type: ignore[import-not-found]

        return validate_capture_record
    except ImportError:
        return None


def validate_capture_record_builtin(record: dict, *, base_dir: Path, check_files: bool = True) -> dict:
    for key in ("schema", "path", "format", "width", "height", "parts", "gaps", "capture"):
        assert key in record, f"missing key {key!r} in capture record"
    assert isinstance(record["width"], int) and record["width"] > 0, record
    assert isinstance(record["height"], int) and record["height"] > 0, record
    assert isinstance(record["parts"], list), record
    assert isinstance(record["gaps"], list), record
    if check_files:
        pic_path = Path(record["path"])
        if not pic_path.is_absolute():
            pic_path = base_dir / pic_path
        assert pic_path.is_file(), f"missing output file: {pic_path}"
        for strip in record.get("strips", []):
            sp = Path(strip["path"])
            if not sp.is_absolute():
                sp = base_dir / sp
            assert sp.is_file(), f"missing strip file: {sp}"
    return record


FARI_VALIDATOR = discover_fari_validator()


def png_size(path: Path) -> tuple[int, int]:
    raw = path.read_bytes()
    assert raw[:8] == b"\x89PNG\r\n\x1a\n", f"not a PNG: {path}"
    w, h = struct.unpack(">II", raw[16:24])
    return w, h


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def decode_png_rgba(path: Path) -> tuple[int, int, bytes]:
    raw = path.read_bytes()
    assert raw[:8] == b"\x89PNG\r\n\x1a\n", f"not a PNG: {path}"
    pos = 8
    width = height = bit_depth = color_type = 0
    idat = bytearray()
    while pos + 8 <= len(raw):
        length, ctype = struct.unpack(">I4s", raw[pos : pos + 8])
        pos += 8
        chunk = raw[pos : pos + length]
        pos += length + 4
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, comp, filt, interlace = struct.unpack(">IIBBBBB", chunk)
            assert bit_depth == 8 and comp == 0 and filt == 0 and interlace == 0, (path, bit_depth, color_type)
            assert color_type in (2, 6), f"unsupported PNG color type {color_type} in {path}"
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break
    bpp = 4 if color_type == 6 else 3
    stride = width * bpp
    decompressed = zlib.decompress(bytes(idat))
    assert len(decompressed) == height * (stride + 1), (path, len(decompressed), height, stride)

    prev = bytearray(stride)
    out = bytearray(width * height * 4)
    in_pos = 0
    for y in range(height):
        ftype = decompressed[in_pos]
        in_pos += 1
        row = bytearray(decompressed[in_pos : in_pos + stride])
        in_pos += stride
        if ftype == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif ftype == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif ftype == 3:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + _paeth(a, b, c)) & 0xFF
        elif ftype != 0:
            raise AssertionError(f"unsupported PNG filter {ftype} in {path}")
        prev = row
        dst_off = y * width * 4
        if bpp == 4:
            out[dst_off : dst_off + width * 4] = row
        else:
            for x in range(width):
                s = x * 3
                d = dst_off + x * 4
                out[d] = row[s]
                out[d + 1] = row[s + 1]
                out[d + 2] = row[s + 2]
                out[d + 3] = 255
    return width, height, bytes(out)


def decode_image_rgba(path: Path) -> tuple[int, int, bytes]:
    if path.suffix.lower() == ".png":
        return decode_png_rgba(path)
    if path.suffix.lower() == ".jxl":
        djxl = shutil.which("djxl")
        if djxl is not None:
            with tempfile.NamedTemporaryFile(suffix=".png", delete=False) as tf:
                tmp_png = Path(tf.name)
            try:
                subprocess.run([djxl, str(path), str(tmp_png)], check=True, capture_output=True)
                return decode_png_rgba(tmp_png)
            finally:
                tmp_png.unlink(missing_ok=True)
        magick = shutil.which("magick")
        if magick is not None:
            with tempfile.NamedTemporaryFile(suffix=".png", delete=False) as tf:
                tmp_png = Path(tf.name)
            try:
                subprocess.run([magick, str(path), str(tmp_png)], check=True, capture_output=True)
                return decode_png_rgba(tmp_png)
            finally:
                tmp_png.unlink(missing_ok=True)
        raise AssertionError(f"neither djxl nor magick available to decode {path}")
    raise AssertionError(f"unsupported image format: {path}")


def hash_u32(x: int) -> int:
    x &= 0xFFFFFFFF
    x ^= x >> 16
    x = (x * 0x7FEB352D) & 0xFFFFFFFF
    x ^= x >> 15
    x = (x * 0x846CA68B) & 0xFFFFFFFF
    x ^= x >> 16
    return x


def expected_doc_row_rgba(doc_x0: int, dy: int, width: int) -> bytes:
    """Matches doc_pixel_rgb(dx, dy) in tests/e2e/scroll_client.c exactly."""
    if (dy % 64) >= 50:
        return b"\xf6\xf4\xee\xff" * width
    by = dy // 16
    ly = dy % 16
    in_glyph_y = 3 <= ly < 13
    bit_row = ((ly - 3) // 2) * 4 if in_glyph_y else 0
    row = bytearray(width * 4)
    x = 0
    while x < width:
        dx = doc_x0 + x
        bx = dx // 12
        lx0 = dx % 12
        run = min(12 - lx0, width - x)
        h = hash_u32(((bx * 73856093) ^ (by * 19349663) ^ 0x9E3779B9) & 0xFFFFFFFF)
        bg = bytes((240 + (h & 7), 238 + ((h >> 3) & 7), 230 + ((h >> 6) & 7), 255))
        fg = bytes((24 + ((h >> 8) & 63), 28 + ((h >> 14) & 63), 42 + ((h >> 20) & 95), 255))
        for k in range(run):
            lx = lx0 + k
            px = bg
            if in_glyph_y and 2 <= lx < 10:
                bit = bit_row + ((lx - 2) // 2)
                if ((h >> (bit & 31)) & 1) != 0:
                    px = fg
            off = (x + k) * 4
            row[off : off + 4] = px
        x += run
    return bytes(row)


def verify_rect_pixels(
    label: str,
    rgba: bytes,
    img_w: int,
    x0: int,
    y0: int,
    rect_w: int,
    rect_h: int,
    doc_x0: int,
    doc_y0: int,
) -> None:
    for r in range(rect_h):
        exp = expected_doc_row_rgba(doc_x0, doc_y0 + r, rect_w)
        off = ((y0 + r) * img_w + x0) * 4
        got = rgba[off : off + rect_w * 4]
        if got != exp:
            for c in range(rect_w):
                if got[c * 4 : c * 4 + 4] != exp[c * 4 : c * 4 + 4]:
                    raise AssertionError(
                        f"{label}: pixel mismatch at ({x0 + c}, {y0 + r}) doc=({doc_x0 + c}, {doc_y0 + r}): "
                        f"got={tuple(got[c * 4 : c * 4 + 4])} exp={tuple(exp[c * 4 : c * 4 + 4])}"
                    )


def verify_transparent_rect(label: str, rgba: bytes, img_w: int, x0: int, y0: int, rect_w: int, rect_h: int) -> None:
    zero_row = b"\x00\x00\x00\x00" * rect_w
    for r in range(rect_h):
        off = ((y0 + r) * img_w + x0) * 4
        got = rgba[off : off + rect_w * 4]
        if got != zero_row:
            for c in range(rect_w):
                a = got[c * 4 + 3]
                if a != 0:
                    raise AssertionError(f"{label}: expected transparent unseen pixel at ({x0 + c}, {y0 + r}), got alpha={a}")


def remap_paths(record: dict, run_dir: Path) -> dict:
    """Map in-sandbox /tmp/out/run paths to host build/e2e/run paths."""
    text = json.dumps(record).replace("/tmp/out/run", str(run_dir))
    return json.loads(text)


def load_and_validate(json_path: Path, run_dir: Path) -> dict:
    raw = json.loads(json_path.read_text(encoding="utf-8"))
    remapped = remap_paths(raw, run_dir)
    if FARI_VALIDATOR is not None:
        return FARI_VALIDATOR(remapped, base_dir=run_dir, check_files=True)
    return validate_capture_record_builtin(remapped, base_dir=run_dir, check_files=True)


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: verify.py ROTULUS_BIN BUILD_E2E_RUN_DIR", file=sys.stderr)
        return 2
    rotulus = Path(sys.argv[1]).resolve()
    run_dir = Path(sys.argv[2]).resolve()

    if FARI_VALIDATOR is None:
        print("e2e verify: fari not found; using built-in capture record validation")

    # Region in tests/e2e/run.sh is 160,120 480x360 on scale=1 output.
    reg_x, reg_y, reg_w, reg_h = 160, 120, 480, 360

    # 1. Doctor output.
    doctor = (run_dir / "doctor.txt").read_text(encoding="utf-8")
    assert "wayland: ok" in doctor, doctor
    assert "cache: ok" in doctor, doctor
    libraries = re.findall(r"^ok +(libjxl|libcrypto)\.so", doctor, re.M)
    assert libraries == ["libjxl", "libcrypto"], doctor
    assert "cjxl" not in doctor, doctor

    # 2. Simultaneous shots produced two distinct files with exact expected pixels.
    s1 = Path((run_dir / "shot1.out").read_text(encoding="utf-8").strip().replace("/tmp/out/run", str(run_dir)))
    s2 = Path((run_dir / "shot2.out").read_text(encoding="utf-8").strip().replace("/tmp/out/run", str(run_dir)))
    assert s1 != s2, f"simultaneous shots collided: {s1}"
    for label, spath in (("shot1", s1), ("shot2", s2)):
        sw, sh, srgba = decode_image_rgba(spath)
        assert (sw, sh) == (reg_w, reg_h), (label, sw, sh)
        verify_rect_pixels(label, srgba, sw, 0, 0, sw, sh, reg_x, reg_y)

    detail = json.loads((run_dir / "detail.json").read_text())
    assert detail["schema"] == "rotulus/capture-1" and "capture" not in detail
    assert detail["path"] == "/tmp/out/run/detail.png" and detail["format"] == "png"
    manifest = json.loads((run_dir / "detail-strips/strips.json").read_text())
    assert detail["strips"] and detail["strips"] == manifest["strips"]
    for strip in detail["strips"]:
        assert Path(strip["path"].replace("/tmp/out/run", str(run_dir))).is_file()

    # 3. Vertical scroll, idle CPU, peak RSS, strips.json, and exact stitched JXL pixels.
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
    vw, vh, vrgba = decode_image_rgba(Path(vert["path"]))
    assert (vw, vh) == (480, 1320), (vw, vh)
    verify_rect_pixels("vertical.jxl", vrgba, vw, 0, 0, vw, vh, reg_x, reg_y)

    # 4. Sideways + turn scroll (2D + unseen area) pixel-exact verification.
    side = load_and_validate(run_dir / "sideways.json", run_dir)
    assert side["width"] == 480 + 480, side
    assert side["height"] == 360 + 160, side
    assert side["unseen"] is True, side
    assert side["gaps"] == []
    sw, sh, srgba = decode_image_rgba(Path(side["path"]))
    assert (sw, sh) == (960, 520), (sw, sh)
    verify_rect_pixels("sideways.png top", srgba, sw, 0, 0, 960, 360, reg_x, reg_y)
    verify_rect_pixels("sideways.png turn", srgba, sw, 480, 360, 480, 160, reg_x + 480, reg_y + 360)
    verify_transparent_rect("sideways.png unseen", srgba, sw, 0, 360, 480, 160)

    # 5a. Jump that breaks (with bar) + strips (zero bars) + unmark + pixel verification.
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

    bw, bh, brgba = decode_image_rgba(Path(brk["path"]))
    assert (bw, bh) == (brk["width"], brk["height"]), (bw, bh)
    verify_rect_pixels("broken.png part0", brgba, bw, 0, p0["y"], bw, p0["height"], reg_x, reg_y)
    p1_doc_y0 = reg_y + (2560 + reg_h - p1["height"])
    verify_rect_pixels("broken.png part1", brgba, bw, 0, p1["y"], bw, p1["height"], reg_x, p1_doc_y0)

    assert (run_dir / "unmark.out").read_text(encoding="utf-8").strip() == "removed 1 break mark"
    assert (run_dir / "unmark2.out").read_text(encoding="utf-8").strip() == "removed 0 break marks"
    uw, uh, urgba = decode_image_rgba(run_dir / "unmarked.png")
    assert (uw, uh) == (brk["width"], p0["height"] + p1["height"]), (uw, uh)
    verify_rect_pixels("unmarked.png part0", urgba, uw, 0, 0, uw, p0["height"], reg_x, reg_y)
    verify_rect_pixels("unmarked.png part1", urgba, uw, 0, p0["height"], uw, p1["height"], reg_x, p1_doc_y0)

    # Confirm no strip in break-strips contains a bar.
    for strip in brk["strips"]:
        probe_out = run_dir / f"probe-{strip['index']}.png"
        proc = subprocess.run(
            [str(rotulus), "unmark", strip["path"], "-o", str(probe_out)],
            env=dict(os.environ, ROTULUS_CONFIG="", XDG_CONFIG_HOME=str(run_dir), XDG_CACHE_HOME=str(run_dir / "cache")),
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
    assert metrics["moved_rc"] == 4, f"expected exit 4 when the output moves, got {metrics['moved_rc']}"
    moved = load_and_validate(run_dir / "moved.json", run_dir)
    assert moved["error"]["code"] == "unsupported" and moved["height"] >= 240, moved
    _, _, rgba = decode_png_rgba(run_dir / "moved.png")
    border = sum(rgba[i : i + 4] == b"\xff\x00\xff\xff" for i in range(0, len(rgba), 4))
    assert border == 0, f"{border} pixels of the border in the page"

    assert metrics["partial_rc"] == 4, f"expected exit 4 for late error, got {metrics['partial_rc']}"
    partial = load_and_validate(run_dir / "partial.json", run_dir)
    assert "error" in partial and partial["error"]["code"] == "unsupported", partial
    assert partial["height"] >= 360, partial
    assert (run_dir / "partial.err").read_text(encoding="utf-8").strip() != ""

    # 7. Output scale=2 produces a double-height break bar (160 px at width 480, scale 2 vs 80 px at scale 1).
    scaled = load_and_validate(run_dir / "scaled_break.json", run_dir)
    assert scaled["width"] == 480 and len(scaled["gaps"]) == 1, scaled
    assert scaled["gaps"][0]["mark_height"] == 2 * gap["mark_height"], (scaled["gaps"][0], gap)

    print(
        f"e2e verify: ALL PASSED (pixels verified, "
        f"fari={'yes' if FARI_VALIDATOR is not None else 'builtin'}, "
        f"idle_cpu={idle_pct:.2f}%, peak_hwm={max_hwm_kb / 1024.0:.1f} MiB, "
        f"vert={vert['width']}x{vert['height']}, side={side['width']}x{side['height']}, "
        f"break={brk['width']}x{brk['height']}->unmarked={p0['height'] + p1['height']})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
