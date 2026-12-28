"""Measure literal Unicode edit distance, including spaces and line breaks."""
import hashlib
import itertools
import json
import os
from pathlib import Path
import subprocess
import sys
import time

from PIL import Image, ImageDraw, ImageFont
from rapidfuzz.distance import Levenshtein
from rapidocr import RapidOCR

SAMPLES = {
    "en": ["The train leaves at nine.", "Read the next chapter.", "A quiet walk by the river.", "What time is it?"],
    "pt": ["A estação fica perto daqui.", "Hoje vamos ler juntos.", "Uma xícara de café quente.", "Que horas são?"],
    "zh": ["今天我们一起去图书馆。", "请打开书本看下一页。", "小猫正在窗边睡觉。", "明天早上几点出发？"],
    "ja": ["今日は図書館に行きます。", "次のページを開いてください。", "猫が窓のそばで寝ています。", "明日は何時に出発しますか？"],
    "ko": ["오늘은 도서관에 갑니다.", "다음 페이지를 읽어 주세요.", "고양이가 창가에서 자고 있어요.", "내일 몇 시에 출발합니까?"],
}
BIN = Path(sys.argv[1]).resolve()
ROOT = Path(os.environ["XDG_DATA_HOME"]) / "rotulus/text"
METHOD = "text-recognition/1"


def sample(lang, mono, dark, size, tall):
    if lang in ("en", "pt"):
        font = ImageFont.truetype("DejaVuSansMono.ttf" if mono else "DejaVuSans.ttf", size)
    else:
        index = {"ja": 0, "ko": 1, "zh": 2}[lang] + 5 * mono
        font = ImageFont.truetype("NotoSansCJK-Regular.ttc", size, index=index)
    image = Image.new("RGB", (640, 4096 if tall else 384), "black" if dark else "white")
    draw = ImageDraw.Draw(image)
    lines = SAMPLES[lang] * (16 if tall else 1)
    for n, text in enumerate(lines):
        draw.text((24, 29 + n * 64), text, font=font, fill="white" if dark else "black")
    image.save(ROOT / "test.png")
    return "\n".join(lines)


def reference(variant):
    def model(prefix):
        path, = (path for path in ROOT.glob(prefix + "*") if not path.suffix)
        return str(path)
    return RapidOCR(params={
        "Global.use_cls": False, "Global.log_level": "error",
        "EngineConfig.onnxruntime.intra_op_num_threads": 4,
        "EngineConfig.onnxruntime.inter_op_num_threads": 1,
        "Det.model_path": model("090f04abc" if variant == "small" else "f42c0fbd"),
        "Rec.model_path": model({"tiny": "e16e242de", "small": "6f327246b", "korean": "cd6e2ea50"}[variant]),
    })


def request(proc, lang, variant, serial):
    path = ROOT / "test.png"
    params = {"input": {"media_type": "image/png", "path": str(path),
                        "sha256": hashlib.sha256(path.read_bytes()).hexdigest()},
              "languages": [lang], "variant": variant, "require": ["line-polygons"]}
    packet = {"method": METHOD, "jsonrpc": "2.0", "id": str(serial), "params": params}
    proc.stdin.write(json.dumps(packet) + "\n")
    proc.stdin.flush()
    while True:
        reply = json.loads(proc.stdout.readline())
        if reply.get("method") == "progress":
            continue
        assert "result" in reply and reply["id"] == str(serial), reply
        return reply["result"]


def compare(lang, tall=False):
    variant = {"ja": "small", "ko": "korean"}.get(lang, "tiny")
    ref = reference(variant)
    cases = [(False, False, 16)] if tall else list(itertools.product([False, True], [False, True], [13, 16]))
    errors = [0, 0]
    duration = [0., 0.]
    total = 0
    with subprocess.Popen([BIN, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
        path = str(ROOT / "test.png")
        sample(lang, *cases[0], tall)
        request(proc, lang, variant, 0)
        ref(path)
        for i, case in enumerate(cases, 1):
            expected = sample(lang, *case, tall)
            total += len(expected)
            start = time.monotonic()
            actual = request(proc, lang, variant, i)["text"]
            mid = time.monotonic()
            baseline = "\n".join(ref(path).txts or [])
            duration[0] += mid - start
            duration[1] += time.monotonic() - mid
            for j, text in enumerate((actual, baseline)):
                errors[j] += Levenshtein.distance(expected, text)
            if actual != baseline and os.getenv("VERBOSE"):
                print(case, repr(actual), repr(baseline))
        peak = int(Path(f"/proc/{proc.pid}/status").read_text().split("VmHWM:")[1].split()[0])
        proc.stdin.close()
        assert proc.wait(timeout=5) == 0
    print(lang if not tall else "tall", total, *(round(n*100/total, 3) for n in errors),
          *(round(t*1000/len(cases), 1) for t in duration), round(peak/1024, 1), flush=True)
    return (errors[0]-errors[1])*100 <= total*0.3


def layout():
    font = ImageFont.truetype("DejaVuSans.ttf", 18)
    with subprocess.Popen([BIN, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
        image = Image.new("RGB", (640, 384), "white")
        draw = ImageDraw.Draw(image)
        expected = []
        for x, side in [(30, "Left"), (355, "Right")]:
            for n in range(4):
                text = f"{side} side number {n}"
                draw.text((x, 32 + n * 55), text, font=font, fill="black")
                expected.append(text)
        image.save(ROOT / "test.png")
        result = request(proc, "en", "tiny", 1)
        assert result["text"].splitlines() == expected
        for n, span in enumerate(result["spans"]):
            x, y = span["polygon"][0]
            assert abs(x - (30 if n < 4 else 355)) < 16 and abs(y - (32 + n % 4 * 55)) < 16

        image = Image.new("RGB", (16000, 260), "white")
        draw = ImageDraw.Draw(image)
        draw.text((24, 70), "BEGIN " + "Read the book. " * 103 + " END", font=font, fill="black")
        image.save(ROOT / "test.png")
        result = request(proc, "en", "tiny", 2)
        assert result["text"].startswith("BEGIN") and result["text"].endswith("END")
        assert result["text"].count("book") == 103 and len(result["spans"]) == 1

        image = Image.new("RGB", (384, 512), "white")
        draw = ImageDraw.Draw(image)
        font = ImageFont.truetype("NotoSansCJK-Regular.ttc", 18)
        for i, char in enumerate("今日は図書館に行きます"):
            draw.text((160, 40 + i * 22), char, font=font, fill="black")
        image.save(ROOT / "test.png")
        result = request(proc, "ja", "small", 3)
        assert not result["text"] and "vertical-text-unsupported" in result["warnings"]
        proc.stdin.close()
        assert proc.wait(timeout=5) == 0
    print("Column order, original coordinates, long line and vertical warning passed")


if __name__ == "__main__":
    for variant in ["tiny", "small", "korean"]:
        output = subprocess.check_output([BIN, "enable", METHOD, variant])
        assert json.loads(output.splitlines()[-1])["state"] == "ready"
    print("Language chars C-CER% RapidOCR-CER% C-ms RapidOCR-ms C-peak-MiB")
    passed = [compare(lang) for lang in SAMPLES]
    passed.append(compare("en", True))
    layout()
    sys.exit(not all(passed))
