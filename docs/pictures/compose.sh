#!/usr/bin/env bash
# compose.sh WORK IMAGES: lays the captures out as the README pictures. Called by run.sh.
set -euo pipefail
work=$(realpath "$1") images=$(realpath "$2")
cd "$work"
rm -rf frames && mkdir frames
edge='#cbb795'

# mask WIDTH HEIGHT RADIUS: round corners, so that a picture sits on a light and a dark page alike.
mask() {
    magick -size "$1x$2" xc:black -fill white -draw "roundrectangle 0,0 $(($1 - 1)),$(($2 - 1)) $3,$3" "mask-$1x$2.png"
}
export MAGICK_THREAD_LIMIT=1

# The hero, 900x604 at 1.5: the screen on the left, and on the right the captured file down to the last row seen.
page_h=$(jq .height hero.json) view_h=864
long_w=$((906 * 1040 / page_h))
mask 1035 906 30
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
    options+=(-d "$delay" "$(printf 'frames/%03d.png' $frame)")
    frame=$((frame + 1))
done <path
[ -n "${STILLS:-}" ] || img2webp -loop 0 -lossy -q "${HERO_QUALITY:-62}" -m 4 "${options[@]}" -o "$images/hero.webp" >/dev/null &

# still NAME WIDTH HEIGHT: a rounded still at twice its shown size.
still() {
    mask "$2" "$3" 36
    magick "$1.png" "mask-$2x$3.png" -alpha off -compose CopyOpacity -composite \
        -define webp:alpha-quality=100 -quality 88 "$images/$1.webp"
}
still followed 1380 1208 &
still lost 1380 1208 &

# Two screenshots one under the other, and one scroll capture of the same rows, both on the wallpaper.
headers() {
    magick "${@:2}" -append -resize 640x "$1-paper.png"
    magick wallpaper.png -crop 880x1160+1500+140 +repage "$1-paper.png" -geometry +120+48 -composite "$1.png"
    still "$1" 880 1160
}
headers stacked shot-0.png shot-1.png &
headers joined bars-page.png &

# The strips side by side, in reading order.
magick strips/strip-*.png -resize 540x -background none -gravity north -extent 580x%[fx:h] +append strips-paper.png
strips_h=$(($(magick identify -format %h strips-paper.png) + 96))
magick wallpaper.png -crop "1800x$strips_h+400+300" +repage strips-paper.png \
    -gravity north -geometry +0+48 -composite strips.png
still strips 1800 "$strips_h"
wait
