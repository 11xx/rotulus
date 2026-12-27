#!/usr/bin/env bash
set -euo pipefail
test "$XDG_RUNTIME_DIR" = /run/nested
test "$PWD" = /tmp/out
export XDG_CONFIG_HOME=/run/nested/config XDG_DATA_HOME=/run/nested/data PATH="$PWD/bin:$PATH"
export XDG_CACHE_HOME=$PWD/cache ROTULUS_CONFIG=$PWD/config/shelf.toml
mkdir -p config
printf '[snip]\nnotify = false\ncopy = "none"\n' >"$ROTULUS_CONFIG"
if [ "${3:-}" = glass ]; then
    export GLASS=1
    mkdir -p ~/.cache/hyprland
    hyprctl plugin load "$PWD/umber-glass-hyprland.so"
fi
hyprctl dismissnotify -1 >/dev/null 2>&1 || true
exec python3 -u tests/settings.py "$@"
