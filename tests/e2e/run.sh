#!/usr/bin/env bash
set -euo pipefail
test "$XDG_RUNTIME_DIR" = /run/nested
test "$PWD" = /tmp/out
export XDG_CONFIG_HOME=/run/nested/config XDG_DATA_HOME=/run/nested/data

rotulus=${1:?usage: run.sh ROTULUS SCROLL_CLIENT}
client=${2:?usage: run.sh ROTULUS SCROLL_CLIENT}

work="/tmp/out/run"
rm -rf "$work"
mkdir -p "$work/cache" "$work/shots" "$work/vert-strips" "$work/break-strips"
export XDG_CACHE_HOME="$work/cache"
export ROTULUS_CONFIG="$work/config.toml"
cat >"$ROTULUS_CONFIG" <<EOF
[capture]
fps = 60

[output]
directory = "$work/shots"
EOF

hyprctl dismissnotify -1 >/dev/null 2>&1 || true
sleep 0.3

# 1. Doctor check inside live compositor.
"$rotulus" doctor >"$work/doctor.txt"
mkdir "$work/broken-lib"
for library in $(grep -oE 'lib[a-z_]+\.so.*' "$work/doctor.txt"); do
    : >"$work/broken-lib/$library"
    status=0 word=missing
    [[ $library != libsystemd* ]] || word=optional
    LD_LIBRARY_PATH="$work/broken-lib" "$rotulus" doctor >"$work/broken.txt" || status=$?
    test "$status" = $([ $word = missing ] && echo 1 || echo 0)
    grep -q "^$word  *$library\$" "$work/broken.txt"
    test "$(grep '^ok ' "$work/doctor.txt" | grep -vxFf "$work/broken.txt" | wc -l)" = 1
    rm "$work/broken-lib/$library"
done
echo "e2e: doctor reports each library that cannot load"

# Launch scrolling client.
coproc CLIENT { exec "$client"; }
client_pid=$CLIENT_PID
read -r ready_line <&"${CLIENT[0]}"
echo "e2e: client $ready_line"
sleep 0.25

scroll_to() {
    echo "VIEW $1 $2" >&"${CLIENT[1]}"
    read -r _ <&"${CLIENT[0]}"
}

page_loaded() {
    echo "HOLE $((1 - $1))" >&"${CLIENT[1]}"
    read -r _ <&"${CLIENT[0]}"
}

proc_cpu_ticks() {
    awk '{print $14 + $15}' "/proc/$1/stat" 2>/dev/null || echo 0
}

proc_hwm_kb() {
    awk '/^VmHWM:/ {print $2}' "/proc/$1/status" 2>/dev/null || echo 0
}

wait_ready() {
    local pid=$1
    local ready_file=$2
    local limit=${3:-300}
    local i=0
    while [ ! -e "$ready_file" ]; do
        if ! kill -0 "$pid" 2>/dev/null; then
            echo "e2e: capture process $pid exited before creating $ready_file" >&2
            wait "$pid" || true
            return 1
        fi
        i=$((i + 1))
        if [ "$i" -ge "$limit" ]; then
            echo "e2e: timed out waiting for $ready_file (pid $pid)" >&2
            kill "$pid" 2>/dev/null || true
            wait "$pid" 2>/dev/null || true
            return 1
        fi
        sleep 0.05
    done
}

region="160,120 480x360"

# 2. Two simultaneous shots in the same second produce distinct files.
"$rotulus" shot --geometry "$region" --format png >"$work/shot1.out" &
p1=$!
"$rotulus" shot --geometry "$region" --format png >"$work/shot2.out" &
p2=$!
wait "$p1"
wait "$p2"

# A file capture must leave even an abandoned store entry untouched.
test -S "$XDG_RUNTIME_DIR/${WAYLAND_DISPLAY##*/}"
test "$WAYLAND_DISPLAY" = "${WAYLAND_DISPLAY##*/}"
test -z "${WAYLAND_SOCKET:-}"
printf 'nested clipboard' | wl-copy --type text/plain
recent="$XDG_CACHE_HOME/rotulus/recent"
mkdir -p -m 700 "$recent"
mkdir "$recent/.discard"
"$rotulus" shot --geometry "$region" -o "$work/detail.png" --format png \
    --strips-dir "$work/detail-strips" --result-json "$work/detail.json" --copy none --no-notify >"$work/detail.out"
test "$(<"$work/detail.out")" = "$work/detail.png"
cmp "$work/detail.png" "$(<"$work/shot1.out")"
test -f "$work/detail-strips/strips.json"
"$rotulus" shot --geometry "$region" --result-json "$work/result-only.json" >"$work/result-only.out"
"$rotulus" shot --geometry "$region" --strips-dir "$work/strips-only" >"$work/strips-only.out"
test -f "$work/result-only.json"
test -f "$work/strips-only/strips.json"
test "$(ls -A "$recent")" = .discard
test "$(wl-paste -n)" = 'nested clipboard'
layers=$(hyprctl layers)
[[ "$layers" != *rotulus-shelf* && "$layers" != *rotulus-scroll-button* ]]
rmdir "$recent/.discard"
echo "e2e: file shots, strips and result JSON left recent pictures, pile and clipboard alone"

# A direct scroll can write its picture to standard output. A background one has none.
"$rotulus" scroll --duration 0.3 --geometry "$region" -o - >"$work/piped.png"
cmp -n 8 "$work/piped.png" "$work/detail.png"
if "$rotulus" scroll --geometry "$region" -o - --format png 2>"$work/background.err"; then
    echo "FAIL: a background scroll accepted standard output" >&2
    exit 1
fi
status=0
"$rotulus" status >"$work/idle.out" || status=$?
test "$status" = 1

# A ready file that cannot be created ends the capture. The dangling link stops even the superuser.
ln -s missing-dir "$work/dangling"
status=0
"$rotulus" scroll --duration 0.3 --geometry "$region" --ready-file "$work/dangling/ready" -o "$work/unready.png" \
    2>"$work/unready.err" || status=$?
test "$status" = 2
grep -q 'could not create ready file' "$work/unready.err"
test ! -e "$work/unready.png"
"$rotulus" scroll --duration 0.3 --geometry "$region" --ready-file "$work/ready" -o "$work/marked.png" >/dev/null
test ! -e "$work/ready"

# Only the record fails: the strips stay, on disk and in the list.
status=0
"$rotulus" shot --geometry "$region" -o "$work/kept.png" --strips-dir "$work/kept-strips" \
    --result-json "$work/dangling/result.json" --json >"$work/kept.json" 2>/dev/null || status=$?
test "$status" = 4
grep -q 'strip-0001.png' "$work/kept.json"
test -f "$work/kept-strips/strips.json"
test -f "$work/kept-strips/strip-0001.png"
echo "e2e: refused outputs, ready files and strips that outlive their record"

# 3. Vertical scroll + idle CPU + peak memory + strips + overlay (auto format -> JXL). A part of the page loads last.
scroll_to 0 0
page_loaded 0
rm -f "$work/ready"
"$rotulus" scroll --foreground --geometry "$region" --ready-file "$work/ready" \
    --strips-dir "$work/vert-strips" --strip-max-height 420 \
    --result-json "$work/vertical.json" >"$work/vertical.out" &
cap_pid=$!
wait_ready "$cap_pid" "$work/ready"
sleep 0.2

clk_tck=$(getconf CLK_TCK)
ticks0=$(proc_cpu_ticks "$cap_pid")
sleep 1.2
ticks1=$(proc_cpu_ticks "$cap_pid")
idle_ticks=$((ticks1 - ticks0))

for y in 80 160 240 320 400 480 560 640 720 800 880 960; do
    scroll_to 0 "$y"
    sleep 0.04
done
sleep 0.15
page_loaded 1
sleep 0.15
vert_hwm=$(proc_hwm_kb "$cap_pid")
"$rotulus" finish
wait "$cap_pid"

# 4. Sideways + turn scroll (2D + unseen area).
scroll_to 0 0
rm -f "$work/ready"
"$rotulus" scroll --foreground --geometry "$region" --ready-file "$work/ready" \
    --format png -o "$work/sideways.png" \
    --result-json "$work/sideways.json" &
cap_pid=$!
wait_ready "$cap_pid" "$work/ready"
sleep 0.15
for x in 80 160 240 320 400 480; do
    scroll_to "$x" 0
    sleep 0.04
done
for y in 80 160; do
    scroll_to 480 "$y"
    sleep 0.04
done
sleep 0.15
side_hwm=$(proc_hwm_kb "$cap_pid")
"$rotulus" finish
wait "$cap_pid"

# 5a. Jump that breaks (default: bar shown) + strips (must never contain a bar) + unmark.
scroll_to 0 0
rm -f "$work/ready"
"$rotulus" scroll --foreground --geometry "$region" --ready-file "$work/ready" \
    --format png -o "$work/broken.png" \
    --strips-dir "$work/break-strips" --strip-max-height 400 \
    --result-json "$work/broken.json" &
cap_pid=$!
wait_ready "$cap_pid" "$work/ready"
sleep 0.15
for y in 80 160; do
    scroll_to 0 "$y"
    sleep 0.04
done
for y in 2400 2480 2560; do
    scroll_to 0 "$y"
    sleep 0.05
done
sleep 0.15
break_hwm=$(proc_hwm_kb "$cap_pid")
"$rotulus" finish
wait "$cap_pid"

# Run unmark on the broken capture and verify overwrite refusal.
"$rotulus" unmark "$work/broken.png" -o "$work/unmarked.png" >"$work/unmark.out"
"$rotulus" unmark "$work/unmarked.png" -o "$work/unmarked2.png" >"$work/unmark2.out"
if "$rotulus" unmark "$work/broken.png" -o "$work/broken.png" 2>"$work/unmark_same.err"; then
    echo "FAIL: unmark allowed overwriting input" >&2
    exit 1
fi

# 5b. Jump with --no-marks.
scroll_to 0 0
rm -f "$work/ready"
"$rotulus" scroll --foreground --no-marks --geometry "$region" --ready-file "$work/ready" \
    --format png -o "$work/broken_nomarks.png" \
    --result-json "$work/broken_nomarks.json" &
cap_pid=$!
wait_ready "$cap_pid" "$work/ready"
sleep 0.15
for y in 80 160 2400 2480 2560; do
    scroll_to 0 "$y"
    sleep 0.05
done
sleep 0.15
"$rotulus" finish
wait "$cap_pid"

# 5c. Jump with config key marks = false.
cat >"$work/nomarks.toml" <<EOF
[output]
marks = false
EOF
scroll_to 0 0
rm -f "$work/ready"
"$rotulus" scroll --config "$work/nomarks.toml" --foreground --geometry "$region" --ready-file "$work/ready" \
    --format png -o "$work/broken_cfg_nomarks.png" \
    --result-json "$work/broken_cfg_nomarks.json" &
cap_pid=$!
wait_ready "$cap_pid" "$work/ready"
sleep 0.15
for y in 80 160 2400 2480 2560; do
    scroll_to 0 "$y"
    sleep 0.05
done
sleep 0.15
"$rotulus" finish
wait "$cap_pid"

# 5d. An output that moves ends the scroll before the border, which stays with the output, enters the region.
scroll_to 0 0
rm -f "$work/ready"
"$rotulus" scroll --foreground --geometry "220,100 350x240" --ready-file "$work/ready" \
    --overlay-color '#FF00FF' --overlay-width 12 --format png -o "$work/moved.png" \
    --result-json "$work/moved.json" 2>"$work/moved.err" &
cap_pid=$!
wait_ready "$cap_pid" "$work/ready"
sleep 0.15
for y in 40 80; do
    scroll_to 0 "$y"
    sleep 0.04
done
hyprctl eval "hl.monitor({output='', mode='1280x720@60', position='60x0', scale=1})" >/dev/null
for y in 120 160 200 240; do
    scroll_to 0 "$y"
    sleep 0.04
done
"$rotulus" finish 2>/dev/null || true
moved_rc=0
wait "$cap_pid" || moved_rc=$?
hyprctl eval "hl.monitor({output='', mode='1280x720@60', position='0x0', scale=1})" >/dev/null
sleep 0.25

# 6. Late error preservation: output scale change mid-capture saves partial picture + JSON error + exit 4.
scroll_to 0 0
rm -f "$work/ready"
"$rotulus" scroll --foreground --geometry "$region" --ready-file "$work/ready" \
    --format png -o "$work/partial.png" \
    --result-json "$work/partial.json" 2>"$work/partial.err" &
cap_pid=$!
wait_ready "$cap_pid" "$work/ready"
sleep 0.15
for y in 80 160; do
    scroll_to 0 "$y"
    sleep 0.04
done
hyprctl eval "hl.monitor({output='', mode='1280x720@60', position='0x0', scale=2})" >/dev/null
partial_rc=0
wait "$cap_pid" || partial_rc=$?

# 7. Scaled output (scale=2): break bar height scales with output scale.
sleep 0.25
scroll_to 0 0
rm -f "$work/ready"
"$rotulus" scroll --foreground --geometry "80,60 240x180" --ready-file "$work/ready" \
    --format png -o "$work/scaled_break.png" \
    --result-json "$work/scaled_break.json" &
cap_pid=$!
wait_ready "$cap_pid" "$work/ready"
sleep 0.15
for y in 80 160 2400 2480 2560; do
    scroll_to 0 "$y"
    sleep 0.05
done
sleep 0.15
"$rotulus" finish
wait "$cap_pid"
hyprctl eval "hl.monitor({output='', mode='1280x720@60', position='0x0', scale=1})" >/dev/null

# Record metrics for host verification.
cat >"$work/metrics.json" <<EOF
{
  "clk_tck": $clk_tck,
  "idle_ticks_1200ms": $idle_ticks,
  "vertical_hwm_kb": $vert_hwm,
  "sideways_hwm_kb": $side_hwm,
  "break_hwm_kb": $break_hwm,
  "moved_rc": $moved_rc,
  "partial_rc": $partial_rc
}
EOF

if [ -n "${CLIENT[1]:-}" ]; then
    echo "QUIT" >&"${CLIENT[1]}" 2>/dev/null || true
fi
wait "$client_pid" 2>/dev/null || true
echo "e2e: compositor run complete (idle_ticks=$idle_ticks vert_hwm=${vert_hwm}kB side_hwm=${side_hwm}kB break_hwm=${break_hwm}kB partial_rc=$partial_rc)"
