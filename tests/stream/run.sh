#!/usr/bin/env bash
set -euo pipefail
test "$XDG_RUNTIME_DIR" = /run/nested
test "$PWD" = /tmp/out
export XDG_CONFIG_HOME=/run/nested/config XDG_DATA_HOME=/run/nested/data
export XDG_CACHE_HOME=/run/nested/cache
client=${1:?usage: run.sh PATTERN_CLIENT TEST_STREAM}
driver=${2:?usage: run.sh PATTERN_CLIENT TEST_STREAM}
hyprctl dismissnotify -1 >/dev/null 2>&1 || true
sleep 0.3
if [ ! -e beside-others ]; then export TIMED=1; fi
"$driver" "$client"
