#!/usr/bin/env bash
set -euo pipefail
harness=$1
run() {
    local skin=$1 scale=$2 part=$3
    local dir
    dir=$(mktemp -d "build/shelf/$skin-$scale-$part.XXXXXX")
    cp -r build/shelf/{rotulus,receiver,tests,scroll_client} "$dir/"
    echo "Starting $dir"
    NESTED_SCALE=$scale NESTED_TIMEOUT=100 "$harness" tests/e2e/shelf.sh "$dir" "$skin" "$part" >"$dir/results" 2>&1 ||
        { cat "$dir/results"; return 1; }
    echo "Passed $dir"
    cat "$dir/results"
}
status=0
for scale in 1 1.25 2; do
    for part in actions pixels; do
        pids=()
        for skin in spines one-bit roll; do
            if (( ${#pids[@]} )); then sleep 5; fi
            run "$skin" "$scale" "$part" &
            pids+=("$!")
        done
        for child in "${pids[@]}"; do
            wait "$child" || status=1
        done
    done
done
exit "$status"
