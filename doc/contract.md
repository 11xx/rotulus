# Capture Contract (`rotulus/capture-1`)

This document specifies the CLI, signal, strip, and JSON contract shared by `scrollshot` and `rotulus` for external consumers (including OCR and TTS pipelines).

## Subcommands

- `shot`: capture one region immediately.
- `scroll`: toggle a background scroll capture, or run synchronously with `--duration SECONDS` or `--foreground` (mutually exclusive).
- `finish`: end the active global scroll capture (`SIGUSR1`) and write its outputs.
- `cancel`: discard the active global scroll capture (`SIGTERM`).
- `status`: report the active global scroll capture state as `rotulus/session-1` JSON, or exit `1` when idle.
- `doctor`: report resolved configuration and external dependencies.

Validation errors (such as `--strip-max-height < 64`, `--foreground --duration`, `--ready-file` in detached mode, or `--no-session` in detached mode) exit with status `2` before capture begins. Starting a `--foreground` or `--duration` scroll capture while another live session is active exits with status `3` unless `--no-session` is passed.

## Global Session Protocol (`rotulus/session-1`)

Every scroll capture (detached toggle, `--foreground`, or `--duration`, unless `--no-session` is passed) claims a single global session under `$XDG_RUNTIME_DIR/rotulus/` (fallback `/tmp/rotulus-<uid>/`):

- `session.lock`: advisory `flock(2)` lock coordinating atomic claims, phase updates, reads, stale cleanup, and releases.
- `session.json`: atomically written (`temp` + `rename(2)`) session metadata:

```json
{"schema": "rotulus/session-1", "pid": 12345, "phase": "capturing", "geometry": "100,200 800x600", "started_at": 1797804430000}
```

- `session.pid`: atomically written `<pid>\n` kept in sync for backward compatibility. If only `session.pid` exists with a live PID, `status`, `finish`, `cancel`, and toggle `scroll` treat it as an active `"capturing"` session with `geometry: null`.
- Phases transition from `"selecting"` (before `slurp` completes, `geometry: null`) or `"starting"` (when `--geometry` is provided) to `"capturing"` (once the initial frame is captured) and `"assembling"` (once the capture loop exits without cancellation).
- Stale records naming dead or zombie PIDs are removed automatically. On exit, a process only unlinks `session.json` and `session.pid` entries that still record its own PID.
- Detached `rotulus scroll` finishes any live global session with `SIGUSR1` and exits `0`; when idle, it forks and waits for the child to claim the session before exiting `0`.

## Foreground Signal Protocol (`scroll --foreground`)

When invoked with `scroll --foreground`:

- The process participates in the global session protocol unless `--no-session` is passed.
- If `--ready-file FILE` is supplied, any pre-existing file at `FILE` is unlinked after session claim succeeds, created atomically immediately after the initial unscrolled frame is captured, and removed on process exit.
- Signal handlers remain active until all outputs finish writing:
  - `SIGUSR1` finishes capture cleanly, writes the archive image, optional strips, and optional result JSON, and exits `0` (repeated `SIGUSR1` signals while finishing are idempotent).
  - `SIGTERM` or `SIGINT` cancels capture cleanly, removes any partial archive, strip, or result files, and exits `130`.

## Strip Output (`--strips-dir DIR`)

When `--strips-dir DIR` is given on `shot` or `scroll`:

- `--strip-max-height PIXELS` must be at least `64` (default `2400`).
- The final stitched image is partitioned vertically into ordered lossless PNG files (`strip-0001.png`, `strip-0002.png`, ...) with height `<= strip_max_height`.
- Cuts prefer quiet blank gutter rows inside the search window before the height limit (`cut_kind = "blank_row"`), ignoring static vertical borders/dividers and producing zero overlap.
- When no quiet row exists inside the search window, the cutter falls back to a small vertical overlap (`cut_kind = "overlap"`).
- The final strip carries `cut_kind = "end"`.

## Missing-Content Gaps (`gaps[]`)

Every entry in `gaps[]` represents an **unrecovered content gap** where rows were genuinely lost after pixel row `after_y` (for example, an unrecovered tracking-loss streak at the end of capture, or a relocalization jump that skipped unseen rows). Transient rejected frames that later re-align continuously against the previous anchor without losing rows are counted in `capture.rejected_frames`, not in `gaps[]`. Downstream consumers can therefore treat any non-empty `gaps[]` as genuinely missing content.

## Result Record (`--json` / `--result-json FILE`)

The emitted `rotulus/capture-1` JSON object carries:

```json
{
  "schema": "rotulus/capture-1",
  "path": "/path/to/archive.jxl",
  "format": "jxl",
  "geometry": "120,80 900x600",
  "height": 4200,
  "width": 900,
  "gaps": [
    {
      "after_y": 1440,
      "reason": "tracking-lost",
      "rejected_frames": 3
    }
  ],
  "strips": [
    {
      "index": 1,
      "path": "/path/to/strips/strip-0001.png",
      "y_start": 0,
      "y_end": 2310,
      "height": 2310,
      "cut_kind": "blank_row"
    }
  ],
  "capture": {}
}
```

Notes:
- `path` and strip `path` values preserve the path form passed by the caller (relative paths remain relative; `path` is `null` when writing to `-` / stdout).
- `capture` is included on `scroll` results and omitted on `shot` results.
- `gaps` is always present (`[]` when no content was lost). `strips` is always present (`[]` when `--strips-dir` was not requested).
- `--result-json FILE` writes this object atomically via temporary file and `rename(2)` as the final completion step; in detached `scroll` mode, `--json` prints the initial session-start record while the background worker writes the completed `rotulus/capture-1` record to `--result-json`.
