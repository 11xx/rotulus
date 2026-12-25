# rotulus

Native C11 Wayland region and scroll capture utility (companion to `fari`), using `umber-shell` directly for its live region border overlay (`src/overlay.c`).

## UI stack boundaries

Before modifying Wayland layer-shell surfaces, border strips, or overlay geometry in `src/overlay.c`, read the sibling `umber-shell` `AGENTS.md` (and `umber-shell/layer.h`, discoverable via `pkg-config --cflags umber-shell`). File reusable surface or compositor workarounds upstream in `umber-shell` rather than keeping them private to `rotulus`.

`umber-shell` and `umber` belong strictly to the `rotulus` CLI binary (`src/overlay.c`). Keep `librotulus.a`, `rotulus.pc`, and all engine code under `src/engine/` free of `umber`, `umber-shell`, and `SDL3` dependencies.

## Non-obvious invariants

- Keep `rotulus` focused on Wayland screencopy, cursor-free capture, strip alignment, and capture session records; speech synthesis and reading library management stay in `fari`.
- `librotulus.a` exports only the public symbols declared in `include/rotulus/*.h`, partitioned by subsystem (`rotulus_base.o`, `rotulus_io.o`, `rotulus_page.o`, `rotulus_stream.o`) so Wayland protocol `*_interface` symbols and private engine helpers stay localized and headless I/O consumers do not pull in `wayland-client`.
- On Wayland compositors such as Hyprland, `ush_layer_strip_*` relies on the parent surface carrying an attached buffer after configure so border strips map reliably.
- Never leak captured screen imagery or user paths into tests, logs, or tracked fixtures.
