#!/usr/bin/env bash
set -euo pipefail
test "$XDG_RUNTIME_DIR" = /run/nested
test "$PWD" = /tmp/out
export XDG_CONFIG_HOME=/run/nested/config XDG_DATA_HOME=/run/nested/data
export XDG_CACHE_HOME=/run/nested/cache ROTULUS_CONFIG=/run/nested/bench.toml
printf '[capture]\nnotify = false\ncopy = "none"\n' >"$ROTULUS_CONFIG"
hyprctl dismissnotify -1 >/dev/null 2>&1 || true
exec python3 -u tests/capture.py "$@"
