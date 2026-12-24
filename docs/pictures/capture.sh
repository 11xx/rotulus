#!/usr/bin/env bash
# Captures the README scenes inside the headless nested Hyprland started by run.sh.
set -eu
export ROTULUS_CONFIG=$PWD/defaults.toml
: >"$ROTULUS_CONFIG"
hyprctl output create headless SHOT
until hyprctl monitors | grep -q "scale: 2"; do
    hyprctl eval 'hl.monitor({ output = "SHOT", mode = "2560x1440@60", position = "1280x0", scale = "2" })'
    sleep .2
done
hyprctl eval 'hl.window_rule({ match = { class = "reader" }, float = true, border_size = 0, rounding = 14 })'
hyprctl dispatch 'hl.dsp.focus({ monitor = "SHOT" })'
hyprctl dispatch 'hl.dsp.cursor.move({ x = 1290, y = 700 })'
# Drawn here, with the same fonts as the window, to compare the captures with.
for look in plain bars; do
    ./reader article.txt $look page $look-expected.png
done
swaybg -o SHOT -i wallpaper.png -m fill 2>/dev/null &
sleep .5

# The window stands at 1632,106 and the page view inside it is the captured region.
screen="1575,58 690x604"
region="1660,154 520x432"
open_reader() {
    coproc READER { exec ./reader article.txt "$1"; }
    read -r last <&"${READER[0]}"
    sleep .3
    hyprctl dispatch 'hl.dsp.window.move({ x = 1632, y = 106 })'
    sleep .3
}
close_reader() {
    kill "$READER_PID"
    wait "$READER_PID" 2>/dev/null || true
}
scroll_to() {
    echo "$1" >&"${READER[1]}"
    read -r _ <&"${READER[0]}"
}
start() {
    rm -f ready
    ./rotulus scroll --foreground --geometry "$region" --ready-file ready "$@" &
    capture=$!
    until [ -e ready ]; do sleep .02; done
    sleep .2
}

# The hero: the page scrolls to its end, one picture of the screen per step.
open_reader plain
start --format png -o hero-page.png --result-json hero.json --strips-dir strips --strip-max-height 1300
frame=0
while read -r row _; do
    scroll_to $((row * last / 1000))
    grim -t ppm -g "$screen" "$(printf 'screen-%03d.ppm' $frame)"
    frame=$((frame + 1))
done <path
sleep .3
./rotulus finish
wait "$capture"

# The border while the page is followed, and after a jump that leaves nothing in common between two frames.
scroll_to 0
start --format png -o unused.png
for row in 30 60 90 120 150 180; do
    scroll_to $row
    sleep .1
done
grim -g "$screen" followed.png
scroll_to 760
sleep .4
grim -g "$screen" lost.png
./rotulus cancel
wait "$capture" || true
close_reader

# A page with a fixed header and footer, two views long: a screenshot of each view, then one scroll capture.
open_reader bars
for i in 0 1; do
    scroll_to $((i * 346))
    ./rotulus shot --geometry "$region" --format png -o "shot-$i.png"
done
scroll_to 0
start --format png -o bars-page.png --result-json bars.json
for row in $(seq 20 20 340) 346; do
    scroll_to "$row"
    sleep .04
done
sleep .3
./rotulus finish
wait "$capture"
close_reader
