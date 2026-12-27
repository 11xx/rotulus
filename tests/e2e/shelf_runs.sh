#!/usr/bin/env bash
# shelf_runs.sh HARNESS [SKIN...]: every look at every scale, at most three nested compositors at a time.
# GLASS names umber-glass-hyprland.so and adds one run of each glass look with it.
set -euo pipefail
harness=$1
shift
(( $# )) || set -- spines one-bit roll liquid-glass water
run() {
    local skin=$1 scale=$2 part=$3 glass=${4:-} script=shelf
    case $part in settings-*) script=settings ;; esac
    local dir
    dir=$(mktemp -d "build/shelf/$skin-$scale-$part.XXXXXX")
    cp -r build/shelf/{rotulus,receiver,tests,scroll_client} "$dir/"
    if [ "$glass" ]; then cp "$GLASS" "$dir/umber-glass-hyprland.so"; fi
    echo "Starting $dir"
    NESTED_SCALE=$scale NESTED_TIMEOUT=100 "$harness" "tests/e2e/$script.sh" "$dir" "$skin" "${part#settings-}" "$glass" >"$dir/results" 2>&1 ||
        { echo "Failed $dir"; cat "$dir/results"; return 1; }
    echo "Passed $dir"
    cat "$dir/results"
}
jobs=()
for scale in 1 1.25 2; do
    for part in actions pixels; do
        for skin in "$@"; do jobs+=("$skin $scale $part"); done
    done
done
for skin in "$@"; do
    case $skin in
    spines) jobs+=("spines 1 settings-"{choices,capture,small,reader} "spines 1.25 settings-choices" "spines 2 settings-choices") ;;
    one-bit) jobs+=("one-bit 1.25 settings-capture" "one-bit 2 settings-capture" "one-bit 1 settings-small") ;;
    roll) jobs+=("roll 1 settings-capture" "roll 1.25 settings-capture" "roll 1 settings-small") ;;
    liquid-glass) jobs+=("liquid-glass 1 settings-choices" "liquid-glass 2 settings-capture" "liquid-glass 1 settings-small") ;;
    water) jobs+=("water 1.25 settings-choices" "water 1 settings-capture" "water 1 settings-small") ;;
    esac
done
if [ "${GLASS:-}" ]; then
    for skin in "$@"; do
        case $skin in liquid-glass | water) jobs+=("$skin 1.25 pixels glass" "$skin 2 actions glass" "$skin 1.25 settings-capture glass") ;; esac
    done
fi
status=0 running=0
for job in "${jobs[@]}"; do
    if (( running == 3 )); then
        wait -n || status=1
        running=$((running - 1))
    fi
    # shellcheck disable=SC2086
    run $job &
    running=$((running + 1))
    sleep 5
done
for ((; running; running--)); do
    wait -n || status=1
done
exit "$status"
