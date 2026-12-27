# rotulus

Command-line scroll capture for Wayland, written in C11.

<p align="center">
  <img src="docs/images/hero.webp" width="900" alt="Left, a window on a dark purple wallpaper in which an article about medieval scrolls is scrolled inside an amber border; right, the captured image growing downwards until the whole article stands as one long page">
</p>

Capturing a page larger than its window on Wayland usually means taking several screenshots and joining them by hand. Fixed headers, footers, and floating controls repeat across each join and cut through text or drawings, faded panel edges smear across sharp lines, and scrolling too far leaves content out.

A *rotulus* is a medieval scroll written along its length and read by unrolling it. `rotulus scroll` asks for a region with `slurp`, then listens for screen changes in one capture session while you scroll. It does not scroll the window and needs nothing from the application: it works from the pixels on screen. It requests pointer-free captures from the compositor (which keeps hardware cursors out of every shot and scroll; software cursors composited into the display remain visible).

The capture engine chooses its strategy automatically per frame with no caller flags:

- **Every direction:** scrolls down, up, sideways, and diagonally, keeping unseen corners transparent rather than guessing.
- **Exact first, approximate when needed:** exact anchor matching handles crisp desktop content pixel for pixel, and two-axis phase correlation follows pages scrolling inside compressed video or fractional-scale windows (marking averaged parts in JSON).
- **Clean edges and fixed chrome:** keeps each pixel from its clearest sighting near the middle of the view so faded scroll edges stay sharp, and detects fixed headers, footers, and floating controls so they appear once instead of smearing across the page.
- **Bounded memory and low idle cost:** tiles compress with LZ4 and spill to an unlinked cache file to limit how much of a long page stays in memory, and change-driven capture sleeps with near-zero CPU when the screen is still.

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

Two frames must prove their alignment before they join. The border stays amber while tracking holds and turns rose when a frame cannot be placed. Scroll back until it turns amber again and nothing is lost; if you later bridge two separate parts, rotulus joins them back into one. When capture continues elsewhere and a join cannot be proven, rotulus keeps the parts separate, records the gap in JSON, and by default separates them with a break bar carrying plain text and a Data Matrix code (`--no-marks` omits the bar, and `rotulus unmark` strips verified bars later without re-capturing).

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

Because `rotulus scroll` starts a capture and a second run finishes it, one Hyprland binding does both: `hl.bind("SUPER + S", hl.dsp.exec_cmd("rotulus scroll"))`. `rotulus finish` also ends a capture, `rotulus cancel` discards it, and `rotulus status` reports an active session.

Output is lossless and streamed row by row through built-in `libjxl` and `libpng` (`auto` chooses JPEG XL where it compresses strongly inside the memory cap and PNG on very large or wide transparent pages), saved under `~/Pictures/Screenshots` with collision-safe names such as `rotulus-20261227-153000-scroll.png` by default (`-o page.png` or `-o page.jxl` picks a file). `rotulus shot` captures a region once, `rotulus unmark IMAGE -o OUT` strips break bars from a finished picture, and `rotulus doctor` checks config, cache writability, compositor capture protocols, and `zwlr-layer-shell-v1`; see `rotulus --help` for all options.

## Strips and JSON

```sh
rotulus scroll --strips-dir pages --result-json page.json
```

`--strips-dir` cuts captured parts into lossless PNG pages at quiet rows (never including break bars) and writes `strips.json` before encoding the archive picture so OCR consumers can begin immediately; where no blank row is near, neighbouring strips overlap slightly instead. `--result-json` writes the final dimensions, parts, gaps, and strips atomically once the archive finishes; [fari](https://github.com/11xx/fari), a read-aloud tool, consumes this record. See [doc/contract.md](doc/contract.md) for the JSON schemas, exit codes, and session protocol.

<p align="center">
  <img src="docs/images/strips.webp" width="900" alt="The captured article cut into three PNG pages placed side by side on a dark wallpaper, each cut falling on a blank row between paragraphs and drawings">
</p>

## Install and Library

Needs a Wayland compositor with `ext-image-copy-capture-v1` or `zwlr-screencopy-manager-v1`, plus `zwlr-layer-shell-v1` for the live border overlay; developed and tested on Hyprland. `rotulus doctor` reports what the compositor offers. Install `slurp` for interactive selection or supply `--geometry "X,Y WxH"`.

Building `librotulus.a` needs only a C11 compiler, GNU Make, GNU binutils, `pkg-config`, `wayland-client`, `wayland-scanner`, `wayland-protocols`, `libpng`, `liblz4`, and `libjxl` (with `libjxl_threads`). Building the `rotulus` CLI binary with its live border overlay additionally needs three sibling libraries built from source first, in order: [umber](https://github.com/11xx/umber), [gishur](https://github.com/11xx/gishur), and [umber-shell](https://github.com/11xx/umber-shell) (which need SDL3, Vulkan headers, FreeType, HarfBuzz, and others).

Optional text providers need Jansson, libarchive and OpenSSL via pkg-config, plus Python 3 and jsonschema for their tests (set `ROTULUS_PROVIDERS_REQUIRED=1` to fail if build dependencies are missing).

```sh
export PKG_CONFIG_PATH="$HOME/.local/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
for repo in umber gishur umber-shell rotulus; do
    git clone https://github.com/11xx/$repo
    make -C $repo install PREFIX="$HOME/.local"
done
"$HOME/.local/bin/rotulus" --version
```

`make core-test` runs the CLI tests. `make check` also runs the engine, sanitizer, ABI and synthetic scene tests. It replays the recorded sessions when `rotulus-corpus` exists under `$XDG_CACHE_HOME` (default `~/.cache`), checks the legacy directory if absent, and reports a skip if neither exists. Set `ROTULUS_CORPUS_REQUIRED=1` to require the recordings.

`make install` installs the `rotulus` binary along with the C11/C++26 static library `librotulus.a`, public headers under `include/rotulus/`, and `rotulus.pc` (`pkg-config --cflags --static --libs rotulus`). `librotulus.a` has zero UI, font, `umber`, or `SDL3` dependencies, localizes internal and Wayland protocol symbols so consumers never hit link collisions, and lets headless picture/mark consumers link without `wayland-client`.

`docs/pictures/run.sh` regenerates the pictures above from real captures and fails unless the scroll captures match the page pixel for pixel.

## Licence

Released into the public domain under the [Unlicense](UNLICENSE).
