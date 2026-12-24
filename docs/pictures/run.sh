#!/usr/bin/env bash
# Regenerates the README pictures in docs/images from a real capture inside a headless nested Hyprland.
# Requires pangocairo, grim, swaybg, ImageMagick, libwebp's tools, jq, the P052 font (gsfonts) and NESTED (umber-gallery's tools/nested-hyprland).
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(realpath "$here/../..")
nested=${NESTED:-$root/../umber-gallery/tools/nested-hyprland}
work=${XDG_CACHE_HOME:-$HOME/.cache}/rotulus/pictures
images=$root/docs/images
mkdir -p "$work" "$images"
rm -rf "$work"/{screen-*.ppm,hero-*.png,strips}

make -s -C "$root" build/rotulus
xdg=$(pkg-config --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml
wayland-scanner client-header "$xdg" "$work/xdg-shell-client.h"
wayland-scanner private-code "$xdg" "$work/xdg-shell.c"
# shellcheck disable=SC2046
cc -std=c11 -O2 -Wall -Wextra -I"$work" "$here/reader.c" "$work/xdg-shell.c" -o "$work/reader" \
    $(pkg-config --cflags --libs pangocairo wayland-client) -lm
cp "$root/build/rotulus" "$here/article.txt" "$work/"
"$work/reader" wallpaper "$work/wallpaper.png"

# Thousandths of the way down and milliseconds on screen: five flicks of the wheel with a pause after each.
awk 'BEGIN {
    print 0, 700
    for (flick = 0; flick < 5; flick++) {
        for (i = 1; i <= 18; i++) {
            t = i / 18; t = 1 - (1 - t) ^ 2.6
            printf "%d %d\n", 1000 * (flick + t) / 5 + 0.5, i < 18 ? 50 : flick < 4 ? 350 : 2200
        }
    }
}' >"$work/path"
"$nested/run.sh" "$here/capture.sh" "$work"

# A picture is only worth showing when the capture is the page, pixel for pixel, with nothing missing.
# The page with bars is captured down to its second view, so its footer moves up to there.
magick "$work/bars-expected.png" \( +clone -crop 1040x1476+0+0 +repage \) \
    \( -clone 0 -gravity south -crop 1040x80+0+0 +repage \) -delete 0 -append "$work/bars-expected.png"
for look in hero:plain bars:bars; do
    capture=$work/${look%:*}
    jq -e '.gaps == []' "$capture.json" >/dev/null
    mapfile -t pictures < <(magick "$capture-page.png" "$work/${look#*:}-expected.png" -alpha off -format '%wx%h %#\n' info:)
    [ "${pictures[0]}" = "${pictures[1]}" ] || { echo "$capture-page.png differs from the page" >&2; exit 1; }
done
"$here/compose.sh" "$work" "$images"
