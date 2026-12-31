# rotulus

Wayland screenshots that grow as you scroll.

<p align="center"><img src="docs/images/hero.webp" width="900" alt="On the left, an article about medieval scrolls moves through an amber frame. On the right, the capture grows to show the whole article."></p>

Draw a box and you have a screenshot. If there is more to the page, click **Scroll** and keep scrolling. Click **Stop** when you have seen enough, and the whole page is one picture.

<table><tr>
<td width="50%"><img src="docs/images/stacked.webp" alt="Two screenshots of the same article stacked one under the other. The header and footer of the window repeat in the middle and cut through a drawing of a scroll."></td>
<td width="50%"><img src="docs/images/joined.webp" alt="One rotulus capture of the same rows. The header is once at the top, the drawing is whole, and the footer is once at the bottom."></td>
</tr><tr><td align="center">Two screenshots</td><td align="center">One rotulus capture</td></tr></table>

It works in any program, because it only looks at the screen. You can start halfway down and scroll back up for the title, or move across a map in every direction.

You don't have to scroll slowly either. rotulus captures every refresh of your monitor. On an eight-core desktop it keeps up with 165 Hz, even for a full 2560×1440 screen. Fractional scaling is harder, and there it manages about 125 a second.

## If you scroll too far

<table><tr>
<td width="50%"><img src="docs/images/followed.webp" alt="An article window with an amber border around the part that is being captured."></td>
<td width="50%"><img src="docs/images/lost.webp" alt="The same window after a jump down the page. The border is rose."></td>
</tr></table>

The border turns rose when rotulus has lost its place. Scroll back until something you have already captured comes into view, and it carries on. If you leave a piece out, a bar in the picture shows where.

## Your pictures wait in the corner

<p align="center"><img src="docs/images/pile.webp" width="900" alt="Three pictures above a pile in the corner of the screen, each with a stripe in one of its own colours. The stripe of the middle one is open and holds Scroll, Copy picture, Save and Remove. Another Scroll button stands below the article."></p>

Drag one into a message, or drag the pile to take them all. Nothing lands in your Pictures folder or on your clipboard until you save or copy it. What you don't save is gone after a day, or sooner once there are more than 500 MB.

Would you rather have every picture copied right away? `rotulus settings` changes that, and the look, colour and place of the pile.

## Read the words in a picture

`rotulus text` prints the words in your last picture, and `--copy` puts them on the clipboard. The reading happens on your computer. Run `rotulus text --enable` once to download a reader, or use Tesseract if you have it.

Other programs can add a button to your pictures. [fari](https://github.com/11xx/fari) uses one to read a page aloud. [Add yours](doc/contract.md#actions-of-other-programs).

## Install

rotulus uses four libraries of ours. Clone each and run `make install` in it, in this order: [titellus](https://github.com/11xx/titellus), [umber](https://github.com/11xx/umber), [gishur](https://github.com/11xx/gishur), [umber-shell](https://github.com/11xx/umber-shell). Then do the same here:

```sh
git clone https://github.com/11xx/rotulus
cd rotulus
make install
```

Everything goes into `~/.local`, without `sudo`.

Now give it a key. On Hyprland:

```lua
hl.bind("SUPER + S", hl.dsp.exec_cmd("rotulus"))
```

The same key takes a picture and finishes a scroll. `rotulus --help` shows the rest.

To build it you need a C11 compiler, GNU Make and binutils, `pkg-config`, `xxd`, SDL3, Vulkan headers, FreeType, HarfBuzz, `libjpeg`, `libpng`, `liblz4`, Jansson, OpenSSL, libsystemd, `wayland-scanner` and a recent `wayland-protocols`. Reading text also needs `libarchive` and `curl`, and copying needs `wl-clipboard`.

The capture code is a C library too. The headers in [`include/`](include/rotulus) explain it, and `pkg-config --static --cflags --libs rotulus` says how to link it.

## Before you rely on it

- It is an early version, and parts of the code haven't been reviewed yet.
- It is only tested on Hyprland. Other compositors need `wlr-layer-shell` and either `wlr-screencopy` or `ext-image-copy-capture`. `rotulus doctor` tells you whether yours has them.
- The pointer stays out of your pictures, unless a program draws its own.

## Licence

Public domain, under the [Unlicense](UNLICENSE). The fonts [Barlow Condensed](fonts/BarlowCondensed-OFL.txt), [IM Fell DW Pica](fonts/IMFellDWPica-OFL.txt), [Inter](fonts/Inter-OFL.txt) and [Jersey 15](fonts/Jersey15-OFL.txt) are under the SIL Open Font License.
