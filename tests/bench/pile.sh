#!/usr/bin/env bash
# pile.sh HARNESS OUT [BASE]: measures the pile in the nested desktop and prints one table. BASE is another build of
# the benchmark, which takes turns with this one. LOOKS, SCALES and SIZES narrow a run down.
set -euo pipefail
if [ "${XDG_RUNTIME_DIR:-}" = /run/nested ]; then
    export XDG_CONFIG_HOME=/run/nested/config XDG_DATA_HOME=/run/nested/data PATH="$PWD/bin:$PATH"
    export XDG_CACHE_HOME=$PWD/cache ROTULUS_CONFIG=$PWD/config/shelf.toml
    mkdir -p config
    if [ -e umber-glass-hyprland.so ]; then
        mkdir -p ~/.cache/hyprland
        hyprctl plugin load "$PWD/umber-glass-hyprland.so"
    fi
    hyprctl dismissnotify -1 >/dev/null 2>&1 || true
    exec python3 -u tests/pile.py "$@"
fi
harness=$1 out=$2 base=${3:-}
rm -rf "$out/runs"
running=0 status=0
for look in ${LOOKS:-spines pills one-bit roll liquid-glass water}; do
    for scale in ${SCALES:-1 1.25 2}; do
        dir=$out/runs/$look-$scale
        mkdir -p "$dir/tests" "$dir/new"
        cp "$out/rotulus" "$dir/new/"
        cp "$out/rotulus" build/e2e/scroll_client "$dir/"
        if [ "$base" ]; then
            mkdir "$dir/base"
            cp "$base" "$dir/base/rotulus"
        fi
        if [ "${GLASS:-}" ]; then cp "$GLASS" "$dir/umber-glass-hyprland.so"; fi
        cp tests/bench/pile.py tests/e2e/{selector,snip,verify}.py "$dir/tests/"
        if ((running == ${JOBS:-3})); then
            wait -n || status=1
            running=$((running - 1))
        fi
        NESTED_SCALE=$scale NESTED_TIMEOUT=170 "$harness" tests/bench/pile.sh "$dir" "$look" "${SIZES:-small,medium,large}" >"$dir/log" 2>&1 ||
            { echo "Failed $dir"; tail -5 "$dir/log"; exit 1; } &
        running=$((running + 1))
        sleep 3
    done
done
for ((; running; running--)); do
    wait -n || status=1
done
python3 tests/bench/pile.py table "$out"/runs/*/results.json
exit "$status"
