#!/usr/bin/env bash
set -euo pipefail
client=${1:?usage: run.sh PATTERN_CLIENT TEST_STREAM}
driver=${2:?usage: run.sh PATTERN_CLIENT TEST_STREAM}
hyprctl dismissnotify -1 >/dev/null 2>&1 || true
sleep 0.3
"$driver" "$client"
