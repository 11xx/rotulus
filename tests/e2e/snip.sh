#!/usr/bin/env bash
set -euo pipefail
test "$XDG_RUNTIME_DIR" = /run/nested
test "$PWD" = /tmp/out
export XDG_CACHE_HOME=$PWD/cache
export ROTULUS_CONFIG=$PWD/snip.toml
printf '[snip]\nnotify = false\n' >"$ROTULUS_CONFIG"
hyprctl dismissnotify -1 >/dev/null 2>&1 || true
exec python3 -u tests/snip.py
