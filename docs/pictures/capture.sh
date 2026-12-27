#!/usr/bin/env bash
# Captures the README scenes inside the headless nested Hyprland started by run.sh.
set -euo pipefail

test "$XDG_RUNTIME_DIR" = /run/nested
test "$PWD" = /tmp/out
export XDG_CACHE_HOME="$PWD/cache"
mkdir -p "$XDG_CACHE_HOME"
export ROTULUS_CONFIG="$PWD/defaults.toml"
: >"$ROTULUS_CONFIG"

swaybg_pid=""
cleanup() {
    if [ -n "$swaybg_pid" ]; then
        kill "$swaybg_pid" 2>/dev/null || true
        wait "$swaybg_pid" 2>/dev/null || true
    fi
}
trap cleanup EXIT

hyprctl output create headless SHOT
mon_tries=0
until hyprctl monitors | grep -q "scale: 2"; do
    mon_tries=$((mon_tries + 1))
    if [ "$mon_tries" -ge 50 ]; then
        echo "capture.sh: timed out waiting for SHOT output at scale 2" >&2
        exit 1
    fi
    hyprctl eval 'hl.monitor({ output = "SHOT", mode = "2560x1440@60", position = "1280x0", scale = "2" })'
    sleep .2
done
hyprctl eval 'hl.window_rule({ match = { class = "reader" }, float = true, border_size = 0, rounding = 14 })'
hyprctl dispatch 'hl.dsp.focus({ monitor = "SHOT" })'
hyprctl dispatch 'hl.dsp.cursor.move({ x = 1290, y = 700 })'

# Drawn here, with the same fonts as the window, to compare the captures with.
for look in plain bars; do
    ./reader article.txt "$look" page "$look-expected.png"
done
swaybg -o SHOT -i wallpaper.png -m fill 2>/dev/null &
swaybg_pid=$!
sleep .5

# The window stands at 1632,106 and the page view inside it is the captured region.
screen="1575,58 690x604"
region="1660,154 520x432"
run_seq=0
capture_err=""

open_reader() {
    coproc READER { exec ./reader article.txt "$1"; }
    reader_pid=$READER_PID
    read -r last <&"${READER[0]}"
    sleep .3
    hyprctl dispatch "hl.dsp.window.move({ x = ${2:-1632}, y = ${3:-106} })"
    sleep .3
}
close_reader() {
    if [ -n "${reader_pid:-}" ]; then
        kill "$reader_pid" 2>/dev/null || true
        wait "$reader_pid" 2>/dev/null || true
        reader_pid=""
    fi
}
scroll_to() {
    echo "$1" >&"${READER[1]}"
    read -r _ <&"${READER[0]}"
}
wait_ready() {
    local pid=$1
    local err_log=$2
    local limit=300
    local i=0
    while [ ! -e ready ]; do
        if ! kill -0 "$pid" 2>/dev/null; then
            echo "capture.sh: rotulus ($pid) exited before creating ready file" >&2
            cat "$err_log" >&2 || true
            wait "$pid" || true
            return 1
        fi
        i=$((i + 1))
        if [ "$i" -ge "$limit" ]; then
            echo "capture.sh: timed out waiting for ready file (pid $pid)" >&2
            cat "$err_log" >&2 || true
            kill "$pid" 2>/dev/null || true
            wait "$pid" 2>/dev/null || true
            return 1
        fi
        sleep .05
    done
}
check_overlay_log() {
    local err_log=$1
    if grep -q "overlay disabled" "$err_log" 2>/dev/null; then
        echo "capture.sh: overlay unexpectedly disabled:" >&2
        cat "$err_log" >&2
        return 1
    fi
}
start() {
    run_seq=$((run_seq + 1))
    capture_err="rotulus-$run_seq.err"
    rm -f ready "$capture_err"
    ./rotulus scroll --foreground --geometry "$region" --ready-file ready "$@" 2>"$capture_err" &
    capture=$!
    wait_ready "$capture" "$capture_err"
    check_overlay_log "$capture_err"
    sleep .2
}

# The hero: the page scrolls to its end, one picture of the screen per step.
open_reader plain
start --format png -o hero-page.png --result-json hero.json --strips-dir strips --strip-max-height 1300
frame=0
while read -r row _; do
    scroll_to $((row * last / 1000))
    grim -t ppm -g "$screen" "$(printf 'screen-%03d.ppm' "$frame")"
    frame=$((frame + 1))
done <path
sleep .3
./rotulus finish
wait "$capture"
check_overlay_log "$capture_err"

# The border while the page is followed, and after a jump that leaves nothing in common between two frames.
scroll_to 0
start --format png -o unused.png
for row in 30 60 90 120 150 180; do
    scroll_to "$row"
    sleep .1
done
grim -g "$screen" followed.png
scroll_to 760
sleep .4
grim -g "$screen" lost.png
./rotulus cancel
wait "$capture" || true
check_overlay_log "$capture_err"
close_reader

# A page with a fixed header (48) and footer (40), leaving 344 logical rows of scrolling content per view.
open_reader bars
for i in 0 1; do
    scroll_to $((i * 344))
    ./rotulus shot --geometry "$region" --format png -o "shot-$i.png"
done
scroll_to 0
start --format png -o bars-page.png --result-json bars.json
for row in 56 112 168 224 280 344; do
    scroll_to "$row"
    sleep .06
done
sleep .3
./rotulus finish
wait "$capture"
check_overlay_log "$capture_err"
close_reader

# The title, the hanging roll and the horizontal roll in the comparison below it.
open_reader plain 1700 112
capture_region() {
    scroll_to "$1"
    ./rotulus --copy none --no-notify --geometry "$2" >/dev/null
}
capture_region 0   "1728,160 520x340"
capture_region 270 "1852,234 272x268"
capture_region 564 "1764,409 284x180"
python3 tests/pile.py
close_reader
