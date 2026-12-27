# Changelog

Notable user-facing changes, projected from the repository's Arc ledger by `arc changelog --write`.

The format follows [Keep a Changelog](https://keepachangelog.com/).

## [Unreleased]

## [2026.12.27] - 2026-12-27

### Added

- Draw a box around a region on Wayland. Hold Space to move the box before
  releasing the mouse.

- Use `rotulus snip` to copy a region to the clipboard through `wl-copy`, or
  `rotulus shot` to save it directly to a file.

- Scroll in any direction to capture a page as one lossless PNG or JPEG XL
  picture. The border shows when to scroll back for more overlap. By
  default, a bar separates parts that could not be joined.

- Snips and scrolls are temporary PNGs by default. Choose how long to keep
  them and how much space to set aside. Save a permanent copy with
  `rotulus recent save last`.

- Drag one picture or the whole pile from the corner of the screen. Start a
  scroll capture from a snip without drawing the box again.

- Read text from a recent picture or PNG with `rotulus text`. Add `--copy`
  to put the words on the clipboard. Choose a local PP-OCR model to download
  or use installed Tesseract language packs.

- Export long captures as PNG pages and a JSON record for other tools.

- Use the capture and image-writing library from C or C++.
