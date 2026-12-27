#!/usr/bin/env bash
# compose.sh WORK IMAGES: lays the captures out as the README pictures. Called by run.sh.
set -euo pipefail
work=$(realpath "$1") images=$(realpath "$2")
cd "$work"
rm -rf frames && mkdir frames
edge='#cbb795'

# mask FILE WIDTH HEIGHT RADIUS: round corners, so that a picture sits on a light and a dark page alike.
mask() {
    magick -size "$2x$3" xc:black -fill white -draw "roundrectangle 0,0 $(($2 - 1)),$(($3 - 1)) $4,$4" "$1"
}
export MAGICK_THREAD_LIMIT=1
pids=()

# The hero, 900x604 at 1.5: the screen on the left, and on the right the captured file down to the last row seen.
page_h=$(jq .height hero.json) view_h=864
long_w=$((906 * 1040 / page_h))
mask mask-1035x906.png 1035 906 30
magick hero-page.png -resize "${long_w}x906!" long.png
hero_frame() {
    local shown=$(((view_h + $2 * (page_h - view_h) / 1000) * 906 / page_h))
    magick -size 1350x906 xc:none \
        \( "$(printf 'screen-%03d.ppm' "$1")" -resize 1035x906! mask-1035x906.png -alpha off -compose CopyOpacity -composite \) \
        -compose over -geometry +0+0 -composite \
        \( long.png -crop "${long_w}x$shown+0+0" +repage -fill none -stroke "$edge" -strokewidth 2 \
            -draw "rectangle 0,0 $((long_w - 1)),$((shown - 1))" \) \
        -geometry "+$((1350 - long_w))+0" -composite "$(printf 'frames/%03d.png' "$1")"
}
export -f hero_frame
export page_h view_h long_w edge
awk '{ print NR - 1, $1 }' path | xargs -P "$(nproc)" -L 1 bash -c 'hero_frame "$@"' _
frame=0 options=()
while read -r _ delay; do
    options+=(-d "$delay" "$(printf 'frames/%03d.png' "$frame")")
    frame=$((frame + 1))
done <path
if [ -z "${STILLS:-}" ]; then
    img2webp -loop 0 -lossy -q "${HERO_QUALITY:-62}" -m 4 "${options[@]}" -o "$images/hero.webp" >/dev/null &
    pids+=($!)
fi

# still NAME WIDTH HEIGHT: a rounded still at twice its shown size.
still() {
    local mask_file="mask-$1.png"
    mask "$mask_file" "$2" "$3" 36
    magick "$1.png" "$mask_file" -alpha off -compose CopyOpacity -composite \
        -define webp:alpha-quality=100 -quality 88 "$images/$1.webp"
}
still followed 1380 1208 &
pids+=($!)
still lost 1380 1208 &
pids+=($!)
still pile 1800 1320

# Two screenshots one under the other, and one scroll capture of the same rows, both on the wallpaper.
headers() {
    magick "${@:2}" -append -resize 640x "$1-paper.png"
    magick wallpaper.png -crop 880x1160+1500+140 +repage "$1-paper.png" -geometry +120+48 -composite "$1.png"
    still "$1" 880 1160
}
headers stacked shot-0.png shot-1.png &
pids+=($!)
headers joined bars-page.png &
pids+=($!)

# The strips side by side, in reading order, sizing the wallpaper dynamically so no strip clips.
magick strips/strip-*.png -resize 540x -background none -gravity north -extent 580x%[fx:h] +append strips-paper.png
strips_paper_w=$(magick identify -format %w strips-paper.png)
strips_paper_h=$(magick identify -format %h strips-paper.png)
strips_w=$((strips_paper_w + 60))
if [ "$strips_w" -lt 1800 ]; then
    strips_w=1800
fi
strips_h=$((strips_paper_h + 96))
wall_w=$(magick identify -format %w wallpaper.png)
wall_h=$(magick identify -format %h wallpaper.png)
if [ "$strips_w" -le "$wall_w" ] && [ "$strips_h" -le "$wall_h" ]; then
    crop_x=$(((wall_w - strips_w) / 2))
    crop_y=$(((wall_h - strips_h) / 2))
    magick wallpaper.png -crop "${strips_w}x${strips_h}+${crop_x}+${crop_y}" +repage strips-paper.png \
        -gravity north -geometry +0+48 -composite strips.png
else
    magick wallpaper.png -resize "${strips_w}x${strips_h}^" -gravity center -extent "${strips_w}x${strips_h}" \
        strips-paper.png -gravity north -geometry +0+48 -composite strips.png
fi
still strips "$strips_w" "$strips_h"
for pid in "${pids[@]}"; do
    wait "$pid"
done
