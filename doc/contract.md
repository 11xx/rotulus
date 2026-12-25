# Capture Contract (`rotulus/capture-1`)

This document specifies the CLI, configuration, signal, strip, and JSON contract exposed by `rotulus` for external consumers (including OCR and read-aloud pipelines).

## Subcommands

- `shot`: capture one region immediately.
- `scroll`: toggle a background scroll capture, or run synchronously with `--duration SECONDS` or `--foreground` (mutually exclusive).
- `finish`: end the active global scroll capture (`SIGUSR1`) and write its outputs.
- `cancel`: discard the active global scroll capture (`SIGTERM`).
- `status`: report the active global scroll capture state as `rotulus/session-1` JSON, or exit `1` when idle.
- `unmark IMAGE -o OUT`: find break bars in a lossless PNG or JPEG XL capture and write a copy without them, streaming row bands without loading the whole image. Refuses to overwrite its input and prints the count of removed bars (`stderr` when `-o -`).
- `doctor`: report configuration path, cache directory writability, Wayland output and capture protocol support, `slurp` availability, and built-in JPEG XL support.

## Exit Statuses

- `0`: completed cleanly.
- `1`: idle (for `status`, `finish`, `cancel`) or missing required runtime capability (for `doctor`).
- `2`: validation, configuration, or fatal I/O error before a usable picture could be written (including `--strip-max-height < 64`, `--foreground --duration`, `--ready-file` or `--no-session` in detached mode, `--format jxl -o -`, or `unmark` targeting its own input).
- `3`: starting a `--foreground` or `--duration` scroll capture while another live global session is active (unless `--no-session` is passed).
- `4`: incomplete capture saved after a late error (such as output mode or scale change, cache spill I/O failure, or memory exhaustion) occurring after at least one frame was captured. Everything captured before the error is written to the output path, optional strips and result JSON are written with an additive `error` object, and the reason is printed to standard error.
- `130`: cancelled (`SIGINT`, `SIGTERM`, or cancelled `slurp` region selection).

## Configuration and Output Naming

Configuration lives at `$ROTULUS_CONFIG`, else `$XDG_CONFIG_HOME/rotulus/config.toml`, else `~/.config/rotulus/config.toml`:

- `[capture]`: `fps` is an upper frame-rate limit in frames per second (default `60`; `0` captures every compositor redraw). `--fps` overrides it.
- `[overlay]`: `enabled` (default `true`), `color` / `colour` (`#RRGGBB` or `#RRGGBBAA`, default `#F6C177`), `width` (`1..64`, default `4`).
- `[output]`: `directory` (default `~/Pictures/Screenshots`), `format` (`auto`, `png`, or `jxl`, default `auto`), `marks` (default `true`; `--marks` / `--no-marks` override it), `copy`, `notify`.

When `-o` / `--output` is omitted, `shot` and `scroll` claim a timestamped filename (`YYYYMMDD-HHMMSS-<kind>.<ext>`, then `-2`, `-3`, ...) exclusively with `O_CREAT | O_EXCL` so two captures finishing in the same second never overwrite each other.

When `--format` and `[output].format` are `auto` and the output path does not name `.png` or `.jxl`, `rotulus` delegates to `rot_picture_format`, picking JPEG XL where the lossless encoder reaches a strong compression profile within its memory cap and PNG where it would fall back to minimal effort (very large pages, or wide pages with unseen areas). Standard output (`-`) always writes PNG.

## Break Bars (`--marks` / `--no-marks`)

When tracking cannot prove a join and capture continues elsewhere, the finished picture places the new part below the earlier one separated by an opaque break bar sized to the captured output's scale, carrying both plain text and a Data Matrix payload. Passing `--no-marks` or setting `marks = false` omits the bars. `rotulus unmark IMAGE -o OUT` strips verified bars later without re-capturing.

## Global Session Protocol (`rotulus/session-1`)

Every scroll capture (detached toggle, `--foreground`, or `--duration`, unless `--no-session` is passed) claims a single global session under `$XDG_RUNTIME_DIR/rotulus/` (fallback `/tmp/rotulus-<uid>/`):

- `session.lock`: advisory `flock(2)` lock coordinating atomic claims, phase updates, reads, stale cleanup, and releases.
- `session.json`: atomically written (`temp` + `rename(2)`) session metadata:

```json
{"schema": "rotulus/session-1", "pid": 12345, "phase": "capturing", "geometry": "100,200 800x600", "started_at": 1797804430000}
```

- `session.pid`: atomically written `<pid>\n` kept in sync for compatibility. If only `session.pid` exists with a live PID, `status`, `finish`, `cancel`, and toggle `scroll` treat it as an active `"capturing"` session with `geometry: null`.
- Phases transition from `"selecting"` (before `slurp` completes, `geometry: null`) or `"starting"` (when `--geometry` is provided) to `"capturing"` (once the initial frame is captured) and `"assembling"` (once the capture loop exits without cancellation).
- Stale records naming dead or zombie PIDs are removed automatically. On exit, a process only unlinks `session.json` and `session.pid` entries that still record its own PID.
- Detached `rotulus scroll` finishes any live global session with `SIGUSR1` and exits `0`; when idle, it forks and waits for the child to claim the session before exiting `0`.

## Foreground Signal Protocol (`scroll --foreground`)

When invoked with `scroll --foreground`:

- The process participates in the global session protocol unless `--no-session` is passed.
- If `--ready-file FILE` is supplied, any pre-existing file at `FILE` is unlinked after session claim succeeds, created atomically immediately after the initial unscrolled frame is captured, and removed on process exit.
- Signal handlers remain active until all outputs finish writing:
  - `SIGUSR1` finishes capture cleanly, writes optional strips, the archive image, and optional result JSON, and exits `0` (or `4` if a late capture error occurred). Repeated `SIGUSR1` signals while finishing are idempotent.
  - `SIGTERM` or `SIGINT` cancels capture cleanly, removes any partial strip, archive, or result files, and exits `130`.

## Strip Output (`--strips-dir DIR`)

When `--strips-dir DIR` is given on `shot` or `scroll`:

- `--strip-max-height PIXELS` must be at least `64` (default `2400`).
- Strips are written **before** the archive picture so OCR consumers do not wait on slow JPEG XL encoding of long pages.
- Captured parts are passed as explicit `keep` ranges, so strips never contain a break bar.
- Each strip is an ordered lossless PNG (`strip-0001.png`, `strip-0002.png`, ...) with height `<= strip_max_height`, cut at quiet rows (`cut_kind = "blank_row"`), falling back to a small vertical overlap (`cut_kind = "overlap"`), with `cut_kind = "end"` on the final strip.
- Immediately after all strip PNGs finish and before the archive picture begins encoding, `rotulus` atomically writes `DIR/strips.json` (`rotulus/strips-1`) containing `width`, `height`, `unseen`, `parts`, `gaps`, `strips` (and `error` when incomplete). Waiting readers may begin OCR as soon as `strips.json` appears while `--result-json` remains the final atomic completion marker written after the archive picture finishes.

## Missing-Content Gaps (`gaps[]`)

Every entry in `gaps[]` represents an **unrecovered content gap**:

- `after_y`: the 0-indexed row of the last captured row above the break in the finished picture.
- `reason`: gap reason string (such as `"tracking-lost"`).
- `rejected_frames`: frames that could not be placed before capture resumed (or ended).
- `mark_y`: first row of the drawn break bar in the finished picture (`0` when no bar was drawn).
- `mark_height`: height in pixels of the drawn break bar (`0` when no bar was drawn).

Transient unplaced frames that later rejoin earlier content continuously are counted in `capture.rejected_frames` (`capture.lost`), not in `gaps[]`.

## Result Record (`--json` / `--result-json FILE`)

The emitted `rotulus/capture-1` JSON object carries:

```json
{
  "schema": "rotulus/capture-1",
  "path": "/path/to/archive.jxl",
  "format": "jxl",
  "geometry": "120,80 900x600",
  "height": 4280,
  "width": 900,
  "unseen": false,
  "parts": [
    {
      "x": 0,
      "y": 0,
      "width": 900,
      "height": 1440,
      "averaged": false
    },
    {
      "x": 0,
      "y": 1520,
      "width": 900,
      "height": 2760,
      "averaged": false
    }
  ],
  "gaps": [
    {
      "after_y": 1439,
      "reason": "tracking-lost",
      "rejected_frames": 3,
      "mark_y": 1440,
      "mark_height": 80
    }
  ],
  "strips": [
    {
      "index": 1,
      "path": "/path/to/strips/strip-0001.png",
      "y_start": 0,
      "y_end": 1440,
      "height": 1440,
      "cut_kind": "blank_row"
    }
  ],
  "capture": {
    "attempted_frames": 30,
    "accepted_frames": 24,
    "duplicate_frames": 3,
    "rejected_frames": 3,
    "document_height": 4200,
    "document_travel": 3600,
    "sticky_top": 0,
    "sticky_bottom": 0,
    "frames": 30,
    "same": 3,
    "exact": 24,
    "approximate": 0,
    "lost": 3,
    "fixed_cells": 42,
    "memory_bytes": 18432000,
    "spilled_bytes": 0
  }
}
```

Notes:
- `path` and strip `path` values preserve the path form passed by the caller (relative paths remain relative; `path` is `null` when writing to `-` / stdout).
- `unseen` is `true` when the finished picture contains transparent unseen areas and `false` otherwise.
- `parts` lists each continuous captured piece in order with its position (`x`, `y`), size (`width`, `height`), and `averaged` flag (`true` when approximate matching averaged sightings in that part).
- `capture` is included on `scroll` results and omitted on `shot` results. Existing counter names retain their meanings alongside the engine counters (`frames`, `same`, `exact`, `approximate`, `lost`, `fixed_cells`, `memory_bytes`, `spilled_bytes`).
- `gaps` is always present (`[]` when no content was lost). `strips` is always present (`[]` when `--strips-dir` was not requested).
- `error` is present only when a late capture error ended the run early (exit status `4`), as `{"code": "<status>", "message": "<reason>"}`.
- `--result-json FILE` writes this object atomically via temporary file and `rename(2)` as the final completion step after both strips and the archive image finish.
