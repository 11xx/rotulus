# rotulus

Command-line scroll capture for Wayland, written in C11.

<p align="center">
  <img src="docs/images/hero.webp" width="900" alt="Left, a window on a dark purple wallpaper in which an article about medieval scrolls is scrolled inside an amber border; right, the captured image growing downwards until the whole article stands as one long page">
</p>

Capturing a page taller than its window on Wayland usually means taking several screenshots as you scroll and joining them by hand. Fixed headers and footers repeat across each join and cut through text or drawings, while scrolling too far leaves lines out.

A *rotulus* is a medieval scroll written along its length and read by unrolling it downwards. `rotulus scroll` asks for a region with `slurp`, then captures in the background while you scroll. It does not scroll the window and needs nothing from the application: it works from the pixels on screen. Between frames it finds how far the page moved and adds only the new rows, without the mouse pointer. Scrolling back up at an easy pace repeats nothing, and fixed headers and footers are recognised and kept once.

<table>
<tr>
<td width="50%"><img src="docs/images/stacked.webp" alt="Two screenshots of the same article stacked one under the other on a dark wallpaper, with the fixed Share footer and Reading Room header repeating in the middle and cutting through the scroll drawing"></td>
<td width="50%"><img src="docs/images/joined.webp" alt="One rotulus capture of the same rows, with the header once at the top, the scroll drawing whole, and the footer once at the bottom"></td>
</tr>
<tr>
<td align="center">Two screenshots stacked</td>
<td align="center">One rotulus capture</td>
</tr>
</table>

Two frames must overlap for the page to be followed. The border stays amber while tracking holds and turns rose when two frames do not overlap. Scroll gently back until it turns amber again and nothing is lost. If capture continues from the new place instead, the missing part is recorded as a gap with its position in the JSON result.

<table>
<tr>
<td width="50%"><img src="docs/images/followed.webp" alt="The article window on a dark wallpaper with an amber border around the captured region while rotulus follows the page"></td>
<td width="50%"><img src="docs/images/lost.webp" alt="The same window after jumping further down the article past the previous view, with the border turned rose"></td>
</tr>
<tr>
<td align="center">Amber while the page is followed</td>
<td align="center">Rose after jumping past the overlap</td>
</tr>
</table>

## Usage

```sh
rotulus scroll       # choose a region with slurp, then scroll
rotulus scroll       # run again to finish and write the picture
```

Because `rotulus scroll` starts a capture and a second run finishes it, one Hyprland binding does both: `hl.bind("SUPER + S", hl.dsp.exec_cmd("rotulus scroll"))`. `rotulus finish` also ends a capture, and `rotulus cancel` discards it.

Output is lossless: JPEG XL when `cjxl` is installed, PNG otherwise, saved in `~/Pictures/Screenshots` by default (`-o page.png` picks a file). `rotulus shot` captures a region once with the same output options; see `rotulus --help` for the rest.

## Strips and JSON

```sh
rotulus scroll --strips-dir pages --result-json page.json
```

`--strips-dir` also cuts the picture into PNG pages at blank rows so lines of text stay whole; where no blank row is near, neighbouring pages overlap a little instead. `--result-json` writes the size, gaps and pages so OCR programs can read them in order; [fari](https://github.com/11xx/fari), a read-aloud tool, uses this output. See [doc/contract.md](doc/contract.md) for the JSON format and session protocol.

<p align="center">
  <img src="docs/images/strips.webp" width="900" alt="The captured article cut into three PNG pages placed side by side on a dark wallpaper, each cut falling on a blank row between paragraphs and drawings">
</p>

## Install

Needs a Wayland compositor with `ext-image-copy-capture-v1` or `zwlr-screencopy-manager-v1`, plus layer shell for the border; developed and tested on Hyprland. `rotulus doctor` reports what the compositor offers. At run time it uses `slurp` to choose a region (`cjxl` is optional).

Building needs a C11 compiler, `make`, `pkg-config`, `wayland-scanner`, `wayland-protocols`, `libpng`, and three sibling libraries built from source first, in order: [umber](https://github.com/11xx/umber), [gishur](https://github.com/11xx/gishur) and [umber-shell](https://github.com/11xx/umber-shell) (which need SDL3, Vulkan headers, FreeType, HarfBuzz and others).

```sh
for repo in umber gishur umber-shell rotulus; do
    git clone https://github.com/11xx/$repo
    make -C $repo install PREFIX="$HOME/.local"
done
```

`docs/pictures/run.sh` regenerates the pictures above from real captures and fails unless the scroll captures match the page pixel for pixel.

## Licence

Released into the public domain under the [Unlicense](UNLICENSE).
