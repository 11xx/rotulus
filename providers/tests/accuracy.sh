#!/usr/bin/env bash
set -euo pipefail
root="${XDG_CACHE_HOME:-$HOME/.cache}/rotulus"
mkdir -p "$root"
work=$(mktemp -d "$root/accuracy.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
export HOME="$work" XDG_DATA_HOME="$work/data" XDG_AI_HOME="$work/ai" TMPDIR="$work" UV_CACHE_DIR="$work/uv"
uv run --no-project --python 3.12 --with rapidocr==3.10.1 --with onnxruntime==1.22.0 \
    --with pillow --with rapidfuzz tests/accuracy.py "$1"
