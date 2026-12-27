# rotulus

Wayland screenshots that grow as you scroll.

<p align="center"><img src="docs/images/hero.webp" width="900" alt="On the left, an article about medieval scrolls moves through an amber frame. On the right, the capture grows to show the whole article."></p>

In the article below, the Share link stays at the foot of the window as you read. Stack two screenshots and it cuts right through the drawing of a *rotulus*, a medieval scroll.

Run `rotulus scroll` and draw a box around the article. As you scroll, rotulus uses the overlap between views to fit them together. The drawing stays whole and the Share link appears once, at the foot of the page.

<table><tr>
<td width="50%"><img src="docs/images/stacked.webp" alt="Two screenshots of the same article stacked one under the other on a dark wallpaper, with the fixed Share footer and Reading Room header repeating in the middle and cutting through the scroll drawing"></td>
<td width="50%"><img src="docs/images/joined.webp" alt="One rotulus capture of the same rows, with the header once at the top, the scroll drawing whole, and the footer once at the bottom"></td>
</tr><tr><td align="center">Two screenshots stacked</td><td align="center">One rotulus capture</td></tr></table>

You can start halfway down an article and scroll back for the title, or pan across a map in any direction. Corners you never bring into view stay transparent.

If the amber border turns rose, rotulus has lost its place. Scroll back until a few familiar lines come into view.

<table><tr>
<td width="50%"><img src="docs/images/followed.webp" alt="The article window on a dark wallpaper with an amber border around the captured region while rotulus follows the page"></td>
<td width="50%"><img src="docs/images/lost.webp" alt="The same window after jumping further down the article past the previous view, with the border turned rose"></td>
</tr><tr><td align="center">Amber while the page is followed</td><td align="center">Rose after jumping past the overlap</td></tr></table>

If you keep going, rotulus can start a separate part further down the page. The border turns amber again. Scroll back through the missing stretch and rotulus can join the two parts. If they remain separate, a bar marks the break by default.

## Install

On Linux, your Wayland compositor needs `zwlr-screencopy-manager-v1` or `ext-image-copy-capture-v1` with an output capture source. The border, built-in selector and corner pile use `zwlr-layer-shell-v1`. The selector and pile also need `wp_presentation`. If the selector is unavailable, rotulus tries `slurp`. Install `wl-copy` for clipboard support. Run `rotulus doctor` after installation to check capture support.

Building `librotulus.a` takes a C11 compiler, GNU Make, GNU binutils, `pkg-config`, `wayland-client`, `wayland-scanner`, `wayland-protocols`, `libpng`, `liblz4` and `libjxl` with `libjxl_threads`.

The command-line tool also needs Jansson, OpenSSL’s `libcrypto`, [umber](https://github.com/11xx/umber), [gishur](https://github.com/11xx/gishur) and [umber-shell](https://github.com/11xx/umber-shell). Building the three sibling libraries takes SDL3, Vulkan headers, FreeType, HarfBuzz and `libjpeg`.

For the optional [text providers](providers/CONTRACT.md#bundled-offers), `pkg-config` must find `jansson`, `libarchive` and `openssl`. PP-OCR uses `curl` to download its models and runtime on Linux x86-64. The Tesseract provider uses the system’s `tesseract` and its language packs.

```sh
export PKG_CONFIG_PATH="$HOME/.local/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
for repo in umber gishur umber-shell rotulus; do
    git clone https://github.com/11xx/$repo
    make -C $repo install PREFIX="$HOME/.local"
done
"$HOME/.local/bin/rotulus" --version
```

`make install` includes `librotulus.a` and the headers under `include/rotulus/`. To link the library, use `pkg-config --cflags --static --libs rotulus`.

## Take a screenshot

```sh
rotulus snip                 # copy the selected region to the clipboard
rotulus shot -o detail.png   # save the selected region
rotulus scroll               # select a region, then scroll
rotulus scroll               # run again to finish
```

A snip opens a pile of recent pictures in the bottom right corner. Drag the pile into a message, or hover over it and drag out one picture.

<p align="center"><img src="docs/images/pile.webp" width="900" alt="Three snips above the pile, with Scroll, Copy picture, Save and Remove beside the selected card and another Scroll button below the horizontal scroll in the article"></p>

If a paragraph runs past the bottom of the box you drew, click **Scroll** on the snip’s card. The button also appears briefly beside the box when there’s room. Capture starts from what’s on screen now.

On Hyprland, one binding starts and finishes a scroll capture. Use `hl.bind("SUPER + S", hl.dsp.exec_cmd("rotulus scroll"))`. Run `rotulus cancel` to discard the capture.

By default, snips and scrolls stay in a temporary store for up to 24 hours. Above 500 MB, the oldest pictures go first. Use `rotulus recent list` to see them and `rotulus recent save last` to keep the newest in `~/Pictures/Screenshots`.

For a permanent copy, use `rotulus snip --save` or `rotulus shot`. To save a scroll as a lossless PNG or JPEG XL file, pass `-o page.png` or `-o page.jxl` when you start, or set `output.directory`.

`rotulus text` prints the words in the latest temporary picture. Add `--copy` to put them on the clipboard. Recognition runs locally by default. If PP-OCR needs a model, run `rotulus text --enable` to download it. You can also click **Enable text** in the pile after checking the size and licence.

The capture commands work from the pixels on screen without help from the application. They ask Wayland to omit the pointer. A cursor already drawn into those pixels can still appear.

## Cut a long capture into pages

```sh
rotulus scroll -o page.png --strips-dir pages --strip-max-height 1300 --result-json page.json
rotulus finish               # after scrolling
```

You get the full picture and a set of PNG pages without break bars. Each page is at most 1300 pixels tall. Where rotulus can’t find a clear space to cut, the pages overlap a little.

<p align="center"><img src="docs/images/strips.webp" width="900" alt="The captured article cut into three PNG pages placed side by side on a dark wallpaper, each cut falling on a blank row between paragraphs and drawings"></p>

An OCR tool can start reading the pages as soon as `pages/strips.json` appears. After saving the full picture, rotulus writes `page.json`, the record used by [fari](https://github.com/11xx/fari) to read the capture aloud.

## Reference and tests

`rotulus --help` lists the options. The [capture contract](doc/contract.md) covers configuration, sessions and the JSON files.

`make core-test` runs the CLI tests. `make check` runs the wider suite, skipping recorded sessions if the corpus is missing. Set `ROTULUS_CORPUS_REQUIRED=1` to require them. Provider tests need Python 3 and `jsonschema`. Set `ROTULUS_PROVIDERS_REQUIRED=1` to fail the build if provider dependencies are missing. [The picture script](docs/pictures/run.sh) checks the scroll captures against the original pages pixel for pixel.

## Licence

Released into the public domain under the [Unlicense](UNLICENSE).
