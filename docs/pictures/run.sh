#!/usr/bin/env bash
# Regenerates the README pictures in docs/images (or OUT_DIR) from a real capture inside headless nested Hyprland.
# Requires Python 3, pangocairo, grim, swaybg, ImageMagick, libwebp's tools, jq, P052 font (gsfonts), and
# a clone of https://github.com/11xx/umber-gallery beside this one, or NESTED naming its tools/nested-hyprland.
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(realpath "$here/../..")
if [ -n "${NESTED:-}" ]; then
    nested=$NESTED
elif [ -x "$root/../umber-gallery/tools/nested-hyprland/run.sh" ]; then
    nested=$root/../umber-gallery/tools/nested-hyprland
else
    git_common=$(git -C "$root" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)
    main_root=$([ -n "$git_common" ] && realpath "$git_common/.." 2>/dev/null || true)
    if [ -n "$main_root" ] && [ -x "$main_root/../umber-gallery/tools/nested-hyprland/run.sh" ]; then
        nested=$main_root/../umber-gallery/tools/nested-hyprland
    else
        nested=$root/../umber-gallery/tools/nested-hyprland
    fi
fi
parent=${WORK_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/rotulus/pictures}
images=${OUT_DIR:-$root/docs/images}
mkdir -p "$parent" "$images"
work=$(mktemp -d "$parent/run.XXXXXX")
trap 'if [ $? = 0 ]; then rm -rf "$work"; else echo "the files of this run are in $work" >&2; fi' EXIT
mkdir "$work/tests"

make -s -j2 -C "$root" build/rotulus
xdg=$(pkg-config --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml
wayland-scanner client-header "$xdg" "$work/xdg-shell-client.h"
wayland-scanner private-code "$xdg" "$work/xdg-shell.c"
# shellcheck disable=SC2046
cc -std=c11 -O2 -Wall -Wextra -Wpedantic -Wshadow -Werror -I"$work" "$here/reader.c" "$work/xdg-shell.c" \
    -o "$work/reader" $(pkg-config --cflags --libs pangocairo wayland-client) -lm
cp "$root/build/rotulus" "$here/article.txt" "$work/"
cp "$here/pile.py" "$root"/tests/e2e/{selector,snip,verify}.py "$work/tests/"
"$work/reader" wallpaper "$work/wallpaper.png"

# Thousandths of the way down and milliseconds on screen: five flicks of the wheel with a pause after each.
awk 'BEGIN {
    print 0, 700
    for (flick = 0; flick < 5; flick++) {
        for (i = 1; i <= 18; i++) {
            t = i / 18; t = 1 - (1 - t) ^ 3.8
            printf "%d %d\n", 1000 * (flick + t) / 5 + 0.5, i < 18 ? 50 : flick < 4 ? 350 : 2200
        }
    }
}' >"$work/path"
"$nested/run.sh" "$here/capture.sh" "$work"

# Verify live border overlay rendered and changed color between followed.png and lost.png.
# Captured region (1660,154 520x432) sits inside screen (1575,58 690x604) at +85,+96 logical (+170,+192 physical).
followed_border=$(magick "$work/followed.png" -crop 1040x8+170+184 +repage -format '%#' info:)
lost_border=$(magick "$work/lost.png" -crop 1040x8+170+184 +repage -format '%#' info:)
[ "$followed_border" != "$lost_border" ] || { echo "overlay border did not render or change between followed.png and lost.png" >&2; exit 1; }

# A picture is only worth showing when the capture is the page, pixel for pixel, with nothing missing.
# Bars page is two views long: HEADER_H=48 + 2*(432-48-40)=688 -> 736 logical (1472 physical) + 80 footer.
magick "$work/bars-expected.png" \( +clone -crop 1040x1472+0+0 +repage \) \
    \( -clone 0 -gravity south -crop 1040x80+0+0 +repage \) -delete 0 -append "$work/bars-target.png"
for look in hero:plain-expected bars:bars-target; do
    capture=$work/${look%:*}
    target=$work/${look#*:}.png
    jq -e '.gaps == []' "$capture.json" >/dev/null
    mapfile -t pictures < <(magick "$capture-page.png" "$target" -alpha off -format '%wx%h %#\n' info:)
    [ "${pictures[0]}" = "${pictures[1]}" ] || { echo "$capture-page.png differs from $target" >&2; exit 1; }
done
"$here/compose.sh" "$work" "$images"
