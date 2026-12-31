#!/usr/bin/env bash
set -euo pipefail
test "$XDG_RUNTIME_DIR" = /run/nested
test "$PWD" = /tmp/out
export XDG_CONFIG_HOME=/run/nested/config XDG_DATA_HOME=/run/nested/data
export XDG_CACHE_HOME=$PWD/cache
# In memory: writing a setting waits for the disk, which can take seconds on a busy machine.
export ROTULUS_CONFIG=/run/nested/snip.toml
printf '[snip]\nnotify = false\n' >"$ROTULUS_CONFIG"
hyprctl dismissnotify -1 >/dev/null 2>&1 || true
if [[ ${1:-} == selector ]]; then
    exec python3 -u tests/selector.py
fi
if [[ ${1:-} == beneath ]]; then
    exec python3 -u tests/beneath.py
fi
if [[ ${1:-} == ending ]]; then
    exec dbus-run-session -- python3 -u tests/ending.py
fi
if [[ ${1:-} == monitors ]]; then
    exec python3 -u tests/monitors.py
fi
./rotulus config set select.tool slurp
exec python3 -u tests/snip.py "$@"
