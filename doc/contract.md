# Capture Contract (`rotulus/capture-1`)

Run `rotulus` and draw a box to take a picture. The picture joins the pile as a temporary PNG. The command prints its path or, with `--json`, its item record. Click **Scroll** to capture more of the page and **Stop** when you have seen enough.

**During a global scroll, running `rotulus` finishes it without taking another picture.** This also applies with options such as `--save` or `--json`. Give `--geometry`, `--monitor`, `--screen` or `--boxes` to take a separate picture. A scroll started with `--no-session` is independent.

For compatibility, `rotulus snip` accepts the same capture options and always takes a picture, even during a scroll.

`rotulus --version` prints `rotulus YYYY.MM.DD` and exits without loading configuration. `rotulus --help` lists commands and options.

## Subcommands

- `shot` takes a picture without offering Scroll. It never finishes a scroll. See [file output](#configuration-and-output-naming) for destinations and formats.
- `text` reads a recent capture, a PNG or a lossless JPEG XL file, lists text providers and enables a selected offer.
- `shelf` opens the corner pile of recent pictures.
- `settings` opens the settings card of the [shelf](#capture-shelf).
- `recent` lists, saves, copies, protects and removes temporary pictures.
- `actions` lists the buttons that other programs offer for a picture. `actions run ID [PICTURE]` starts one. See [actions of other programs](#actions-of-other-programs).
- `config get KEY` prints an effective setting. `config set KEY VALUE` updates the configuration.
- `scroll`: toggle a background scroll capture, or run synchronously with `--duration SECONDS` or `--foreground` (mutually exclusive).
- `finish`: end the active global scroll capture (`SIGUSR1`) and write its outputs.
- `cancel`: discard the active global scroll capture (`SIGTERM`).
- `status`: report the active global scroll capture state as `rotulus/session-1` JSON, or exit `1` when idle.
- `unmark IMAGE -o OUT`: find break bars in a lossless PNG or JPEG XL capture and write a copy without them, without holding all of its pixels in memory. A JPEG XL file itself is read whole. Refuses to overwrite its input (including symlinks and hardlinks) and prints the count of removed bars (`stderr` when `-o -`).
- `doctor`: report configuration path and status (honoring `--config`), cache directory writability, Wayland output, capture protocol, and `zwlr-layer-shell-v1` support, `slurp` availability, and whether libcrypto and the optional libsystemd, which it loads on demand, can be loaded.

Options are validated per subcommand; inapplicable flags exit `2`. Use `--` to end option parsing before a positional path.

## Exit Statuses

- `0`: completed cleanly.
- `1`: idle (for `status`, `finish`, `cancel`), a missing required runtime capability (for `doctor`), or a program that failed within two seconds (for `actions run`).
- `2`: validation, configuration, or fatal I/O error before a usable picture could be written (including missing explicit `--config` or `ROTULUS_CONFIG` file, missing `slurp` binary in `PATH` when required, nonpositive dimensions or overflowing values in `--geometry`, inapplicable subcommand flags, `--strip-max-height < 64`, `--foreground --duration`, `--ready-file`, `--no-session` or `-o -` in detached mode, outputs that meet, `--format jxl -o -`, or `unmark` targeting its own input). Also returned when standard output could not be written, even if the work itself was done.
- `3`: starting a `--foreground` or `--duration` scroll capture while another live global session is active (unless `--no-session` is passed). For `text`, [no reader is ready](#recognizing-text).
- `4`: incomplete capture saved after a late error (such as a change of output mode, position or scale, out-of-space `no-space`, cache spill I/O failure, or memory exhaustion) occurring after at least one frame was captured. Also returned when the picture was written but the strips or the result JSON could not be: the picture stays. If the strips failed, `strips` is empty and an earlier set in the folder stays as it was. A set replaces all of an earlier one, even when that had more strips. If only the result JSON failed, the strips and `strips.json` stay, and `--json` lists them. Everything captured before the error is written to the output path, optional strips and result JSON are written with an additive `error` object, and the reason is printed to standard error. For `text`, the reading failed.
- `130`: cancelled (`SIGINT`, `SIGTERM`, or cancelled region selection).

## Configuration and Output Naming

Configuration lives at `$ROTULUS_CONFIG`, else `$XDG_CONFIG_HOME/rotulus/config.toml`, else `~/.config/rotulus/config.toml`. A missing default file selects the defaults. An explicit `--config PATH` or `ROTULUS_CONFIG` must name a regular file. An empty `--config` is refused, while an empty `ROTULUS_CONFIG` counts as unset. Named pipes and process substitution are refused without waiting for a writer. Only `config set` can create a missing explicit file.

- `[capture]`: `fps` limits how many frames a second are captured. The default `0` takes every refresh of the screen. `--fps` overrides it. `copy` defaults to `"auto"` and also accepts `"image"`, `"path"` or `"none"`. `notify` defaults to `true`. Each of these two settings takes precedence over the matching `[snip]` key regardless of section order. `layers` is `"include"` or `"exclude"`, see [overlays](#overlays-on-a-window).
- `[overlay]`: `enabled` (default `true`), `color` / `colour` (`#RRGGBB` or `#RRGGBBAA`, default `#F6C177`), `width` (`1..64`, default `4`).
- `[output]`: `directory` (unset by default), `format` (`auto`, `png`, or `jxl`, default `auto`), `marks` (default `true`; `--marks` / `--no-marks` override it). Legacy `copy` and `notify` keys are accepted as harmless no-ops for existing configs.
- `[select]` sets `tool` to `"own"` (default) or `"slurp"` for interactive captures. The built-in selector falls back to slurp when layer shell, subsurfaces or Wayland presentation feedback is unavailable.
- `[interface]` sets `motion` (default `true`). With `false` the pile, its settings card, the Scroll button, the region selector and the border of a scroll change at once instead of moving or fading.
- `[shelf]` sets `enabled` (default `true`) for automatic opening after a temporary screenshot or scroll and `place`, where the pile stands: a corner (`"bottom-right"` by default, `"bottom-left"`, `"top-right"` or `"top-left"`) or two shares such as `"62% 100%"`, how far across and down the output it stands between the edges. `"50% 50%"` is the centre. `corner` is another name for `place`. The pile opens towards the larger part of the output. The pile and Scroll button use `skin = "spines"` by default. The other looks are `"pills"`, `"one-bit"`, `"roll"`, `"liquid-glass"` and `"water"`. The last two use real glass where the compositor offers it and paint their own background elsewhere. Water reads the brightness of the screen beneath its buttons when the pile opens, when its pictures move and when the Scroll button appears. The reading stays in memory. `size` is `"small"`, `"medium"` (default) or `"large"` and scales the whole pile by 0.8, 1 or 1.25. An output too small to open a large pile gets the medium one. In Spines, `colour` (also `color`) defaults to `"auto"`, which picks a colour from each picture. Set it to a quoted `#RRGGBB` to give the newest picture that colour and derive the others from it. The drag tip appears for four seconds each time the pile opens and pauses under the pointer. Set `hint = false` to hide it. The next capture or `rotulus shelf` applies these settings to an open pile. A choice on the settings card shows at once.
- `[scroll]` sets `button`, the place of the [Scroll and Stop button](#capture-shelf). The default `"box"` is beside the region. A corner such as `"top-right"`, or two shares such as `"50% 90%"` across and down the output, is a fixed place. If the region lies there, the button stands beside it as by default. `escape` and `tray` (both default `true`) offer the [Escape key and the tray icon](#ending-a-scroll) during a scroll.
- `[text]` sets `languages` (a comma-separated string in preference order) and `provider` (a string of the form `ID/VARIANT`). Both default to empty. `ask_download` (default `true`) controls whether interactive consumers may offer a download beside a picture. The settings card always offers it. The CLI always requires explicit enablement.
- `[actions]` sets `enabled`, a comma-separated string with the ids of [actions](#actions-of-other-programs) that a picture offers. It is empty by default.
- `[recent]` sets `max_age_hours` (default `24`) and `max_mb` (default `500`, decimal megabytes). Each accepts an integer from 1 through 4294967295.

Use dotted names, for example `rotulus config set capture.copy path` and `rotulus config get recent.max_mb`. Pass string values without TOML quotes. Edits preserve comments, unknown settings and symbolic links by atomically replacing the validated file at the link target. Unknown keys produce a warning naming the setting and cannot be set through the CLI. An empty `output.directory` means no configured directory.

**Screenshots are temporary by default.** Both `rotulus` and `rotulus shot` keep a recent PNG even with `output.directory` set. Add `--save` for a permanent copy. With `shot --save --format jxl`, the permanent copy is JPEG XL and the recent picture stays PNG.

**File output for scripts.** On `shot`, any of `-o` (`--output`), `--strips-dir` or `--result-json` selects file output. An explicit `--format` without `--save` also selects file output so you can request an automatically named file in that format. These calls write the picture and any requested side files, skip the recent store, leave the clipboard alone and add nothing to the pile. They accept `--copy` and notification flags without acting on them. They reject `--save` and `--text`. The command prints the path or, with `--json`, a `rotulus/capture-1` record.

**Scrolls are temporary by default.** With neither `-o` nor a configured output directory, a scroll writes a recent PNG regardless of the permanent format setting. Its JSON remains `rotulus/capture-1`. Use `-o` or set `output.directory` for a permanent scroll.

Without `-o`, permanent files go to `output.directory` or, when unset, `~/Pictures/Screenshots`. Names follow `rotulus-YYYYMMDD-HHMMSS-<kind>.<ext>`. The file is claimed exclusively with `O_CREAT | O_EXCL`, adding `-2`, `-3` and so on before the extension to prevent collisions.

When `--format` and `[output].format` are `auto` and the output path does not name `.png` or `.jxl`, `rotulus` delegates to `rot_picture_format`, picking JPEG XL, and PNG only for a page wider than 65,536 pixels or beyond what JPEG XL readers accept: 65,536 groups of 256 by 256 pixels, a few of which describe the whole. At 1200 pixels wide that is over 3,000,000 rows. `rotulus` itself opens pictures of up to 4,000,000 pixels a side and 4 GiB unpacked. It still saves a larger page, but shows no preview of it and cannot unmark or convert it. titellus writes JPEG XL files while the page is read. That usually takes under 200 MB, however long the page is, and at worst about 500 MB at 2560 pixels wide. Wider pages take more: up to 1 GB at 65,536 pixels, if a map or a photograph fills them. JPEG XL files from other programs open if they are lossless sRGB with 1, 2, 4 or 8 bits a channel. Others are refused as `unsupported`. Standard output (`-`) always writes PNG.

The picture, the result JSON, the ready file and the strips need places of their own. If one would replace another, or stand where another needs a folder, the command exits 2 before it captures anything. Paths are compared by where they lead, through symbolic links and `..`. Other files may share the strips folder if they are not named `strips.json` or `strip-NNNN.png`.

## Screenshots and recent pictures

```sh
rotulus [shot] [--geometry "X,Y WxH" | --monitor NAME | --screen | --boxes FILE|-]
               [--copy auto|image|path|none] [--layers include|exclude] [--save] [--notify|--no-notify] [--json]
rotulus recent list|clear [--json]
rotulus recent path|copy|protect|remove ID [--json]
rotulus recent save ID [-o PATH] [--json]
rotulus scroll --replaces ID [--foreground | --duration SECONDS]
```

The built-in selector dims each output outside the selection, fading in over 150 ms, and shows its size in logical pixels. Drag with the left button to include both endpoint pixels. Hold Space during a drag to move the region. Escape or right-click cancels without publishing a picture. A region can cross outputs. If their scales differ, the picture has the largest scale among them: that output keeps its own pixels, and the others are stretched to meet it.

`--boxes` reads one logical rectangle per line in the form `X,Y WxH [label]` from a file or standard input (`-`). Click to select the first box containing the pointer, or drag for a custom region. With slurp, selection is restricted to the supplied boxes. `--monitor` selects a Wayland output by name and `--screen` uses the desktop bounds.

On release, the built-in selector gives up input and commits transparent buffers. Capture starts as soon as each output touched by the region confirms presentation. The surfaces stay mapped through the first frame so closing animations cannot appear in the picture. A discarded clear or a two-second presentation timeout fails the capture. Direct geometry, monitor and desktop captures also use the first frame.

With slurp, an earlier selection frame may fade out after the selector exits. Every interactive capture then takes the latest picture after 100 ms without region damage, or the newest available frame after one second of continuing damage. Time in which the compositor does not answer does not count, and a cancel ends the wait.

For temporary screenshots, `--copy` overrides `capture.copy`. The default `auto` leaves the clipboard alone with the pile enabled. It copies the image when `shelf.enabled = false`, when the compositor lacks layer shell or presentation feedback, or when the picture could only be saved outside the store. Use `image` to offer `image/png` through `wl-copy`, `path` to copy the path as text and `none` to leave the clipboard alone. Automatic offers follow capture order even if encodes finish out of order. A missing helper produces a warning and leaves the picture available. `--notify` and `--no-notify` override `capture.notify`. Notifications announce the capture through `notify-send` when present. Without a terminal on standard error, a capture that fails is announced with its reason too. So is a background scroll that cannot start.

Each picture occupies one directory under `$XDG_CACHE_HOME/rotulus/recent/` (fallback `~/.cache/rotulus/recent/`). The store is owned by the current user, mode 0700. Publication renames a complete directory into place under a lock independent of scroll sessions. A directory contains `rotulus-YYYYMMDD-HHMMSS[-n].png` and `item.json`. Extra files count toward the size limit. A `rotulus/item-1` record contains the following fields.

| Field | Meaning |
| --- | --- |
| `schema`, `id`, `kind` | `rotulus/item-1`, sortable decimal string and `snip` or `scroll` |
| `created_at`, optional `keep_until` | Unix milliseconds |
| `geometry`, `outputs`, `scale` | Logical region, intersecting output names and bounds, and pixel scale |
| `width`, `height` | Finished picture size in pixels |
| `file`, `path`, `format` | Basename, absolute temporary path and `png` |
| `bytes`, `digest` | PNG byte count and lowercase hexadecimal SHA-256 of the PNG |
| Optional `saved_path`, `replaces` | Absolute permanent path and ID of a replaced screenshot |
| `layers` | `excluded` or `included`, see [overlays](#overlays-on-a-window) |
| Optional `scrollable` | `false` on a plain `shot`. Without this field, only items of kind `snip` offer Scroll. |

`last` resolves to the newest live item. `list` prints ID, kind and path newest first. `path` prints the temporary path, `copy` offers the PNG and `save` prints the permanent path. Without `-o`, save uses the configured format and directory. An explicit filename selects its format by extension. Permanent copies must be outside the recent store. `remove` and `clear` discard one or all recent pictures and leave permanent copies alone. JSON mode returns the affected record, or an array for list and clear.

If recent publication fails, a screenshot or temporary scroll saves a permanent PNG under `~/Pictures/Screenshots` and exits 4. Standard error and the JSON `error` field explain the fallback. A fallback screenshot has a null `id` and a `saved_path`. A failed strip or result JSON write also exits 4 and keeps the picture.

The store discards items with unreadable records or missing pictures. Other numbered item schemas remain hidden and count toward the size limit. The store checks retention after each admission and beside or after the work of other commands. Expired items are inaccessible. The next store sweep removes unprotected expired files. Size pruning removes the oldest eligible items first. The newest picture is retained even if it exceeds the entire budget, with a warning. `protect` reserves five minutes for a recipient to open a dropped file. During that interval even a removed or expired file stays on disk, and the store can exceed its budget. Clipboard managers and permanent files have independent lifetimes.

`scroll --replaces ID` requires a picture that offers Scroll and uses its region. An explicit geometry must agree. Scrolling begins with a fresh frame. Only a successful scroll with identical output layout, scale, pixel dimensions and pixels in that first frame replaces the original. A moved page keeps both captures subject to normal retention. Cancellation and failure leave the original in place. With a permanent destination, `--replaces` also publishes a recent PNG.

## Capture shelf

With the pile enabled, a temporary screenshot or a temporary scroll starts the shelf or wakes the existing one on the same Wayland display. A scroll that replaces a picture updates an open pile and never opens one. Publication succeeds independently of the shelf. Run `rotulus shelf` to reopen it from recent pictures. The newest picture sits on top. The pile opens on the output where it was taken, goes along with each new picture and otherwise stays on its output. Hover to unfold the pile and use the wheel to reach older pictures. It folds half a second after the pointer has left, and the space between pictures and beside them, up to their buttons, belongs to it. A picture opens its actions when the pointer reaches it. Drag the pile for all pictures or a card for one. Drag with the right button to put the pile somewhere else, on any output. It folds, follows the pointer, stops at the edges and the middle when it comes near them, and saves the place as `shelf.place` when the button is released. Up to seven of its older pictures trail behind it, and when it passes the middle of the screen its parts glide to the other side. `interface.motion = false` turns both off. A pile that was carried to another output stays there, also when the next picture is of another one, until it is closed. Each card offers Copy picture, Save and Remove, using the corresponding `recent` actions. The buttons stand in one order in every look, counted from the picture: Scroll, the text, other programs, Copy picture, Save, Remove. The pressed button shows Copied, Saved or a failure message for about 1.5 seconds. A successful removal dismisses the card, and the next older picture opens in its place. If the pointer rests on another card, that one opens instead. The close button keeps the pictures. The shelf exits on close or when the last picture expires or is removed. It takes no keyboard focus.

Movements never delay anything. Buttons and pictures work in their final places from the first frame, and the pointer can turn a movement around at any time. Each ends within about half a second, after which nothing is drawn. A picture whose text is being read carries a passing light for at most ten seconds. A capture that a movement would pass over makes the pile clear the screen first, as it does when it stands there, and then shows everything in its final place.

The Settings button beside Close opens a card on the same surface. `rotulus settings` opens the same card, in the pile if one is running and otherwise by itself on the output in use, whether pictures exist or not. The command returns 0 as soon as the card can be seen, or 2 with a message if it cannot be shown. If the card is already open, it reads the settings file again. A card that was opened by itself has Close in place of Back. It has five tabs, Look, Place, Capture, Scroll and Text, and opens on the one shown last while the shelf runs. The next picture for the pile brings the pile along and leaves the card open. The card changes `shelf.skin`, `shelf.colour` (only in a look that uses it), `shelf.size`, `shelf.hint`, `shelf.place`, `interface.motion`, `actions.enabled` (only while a program offers an action), `capture.copy`, `capture.layers`, `output.directory`, `overlay.enabled`, `overlay.width`, `overlay.color`, `scroll.button`, `text.languages` and `text.provider`. The pile shows each choice at once, and one `rotulus config set` process at a time writes it to the same file, with the `--config` path the shelf was started with. Under Place the pile is dragged on a small map of the output or on the output itself, and six buttons align it. It stops at the edges and the middle when it comes near them. The Scroll and Stop button has the same map under Scroll, and shows itself in its fixed place. A colour or a place is written when the button is released. Captures do not wait for a write. If a write fails, the card shows the last saved value and says so. The card stays open when the pointer leaves and closes with Back or the Settings button. No picture opens while it is there. If a reader is being installed or a text is being copied when the pile or its card closes, that goes on unseen, and opening the card again shows how far it is. On a small output it shrinks to fit the width and scrolls with the wheel.

Other folder asks the desktop portal for a folder in a separate process and falls back to `zenity`. Without a session bus or `zenity` the choice is hidden.

Languages are kept in the order in which they were chosen, and tags without a button on the card stay in the file. Below them the card lists each free local reader that knows the first language, with its download size or whether it is installed, and names what it does not know. Choose for me leaves `text.provider` empty. If the reader in use needs a download, the card shows its size and licence with an Install button, which enables it without reading a picture. The card offers this even with `text.ask_download = false`. Closing a card that was opened by itself stops a running installation.

Copy text runs the same recognition and clipboard operation as `rotulus text ID --copy` in a separate process. If the chosen offer needs enabling, the shelf shows the download size while the pointer is on Enable text, and `rotulus text --providers` reports the license. Click Enable text to start the download and copy the result. Before downloading, the shelf checks that the provider, variant, exact byte count and license still match the offer. Progress appears beneath the actions in the same unit as the total, for example `12 of 39 MB`. Setting `text.ask_download = false` hides the offer. Opening the pile never starts a download.

For five seconds after a default capture, a Scroll button sits just outside the region, or where `scroll.button` puts it. The next temporary screenshot dismisses it. A plain `shot` offers Scroll neither beside the region nor on its card. If the button would cross the output bounds or the picture, use Scroll on the card. Both actions invoke `scroll --geometry REGION --replaces ID` with the original region and ID. The shelf refreshes when scrolling ends.

During every scroll the button is there as Stop, in the same place, and ends the capture as `rotulus finish` does. It says Saving until the picture is written. The pile folds meanwhile, carries the label Stop scroll and does the same when it is clicked. Neither gets into the picture: a button never stands on the region, and a pile that lies there leaves the screen. Where the button and the pile meet, the button lies on top. If a region fills its output, the button stands on another output. If the region fills every output it has no place, unless the capture is of the [windows](#overlays-on-a-window) alone, and then it lies on the region. [Other ways to end a scroll](#ending-a-scroll) need no place.

Without a running shelf, a scroll with a border starts a process that shows only the button and ends with the scroll. `--no-overlay` and `overlay.enabled = false` leave it out.

Drags offer COPY and `text/uri-list` with PNG files in capture order, oldest first. One picture also offers `image/png`. Dragging reserves the files for five minutes. Dropping leaves them in the pile.

Before selection the shelf hides on every output. Before a direct capture or after selection, all capture commands request a clear of the logical region over a same-user socket under `$XDG_RUNTIME_DIR`. The shelf clears intersecting views, including their shadows, with transparent buffers and empty input regions. It acknowledges after presentation on the affected output. The capture proceeds after at most 150 ms even if the shelf is unavailable, so an unresponsive shelf may remain visible. Closing the connection restores the views after the frame or when the scroll ends, including cancellation and process death. For other capture tools, use `rotulus shelf --hide` before capture and `rotulus shelf --show` afterwards. Both require a running shelf. `rotulus shelf --toggle` is for a key: it closes the pile, as Close does, and reopens it from the recent pictures if none is to be seen. During a scroll the Stop button stays when the pile is closed.

## Ending a scroll

Beside the button and the pile, these end a scroll whatever its region covers:

- The key that started it. The default command and `rotulus scroll` both finish a running scroll.
- Escape, on Hyprland with a Lua configuration. The capture binds the key while it runs, for one press, and that press does not reach the window. It finishes the scroll and keeps the picture. A shortcut of the user on the same key stays and runs too. Set `scroll.escape = false` for a program that needs the key while it is captured. In another compositor, bind a key to `rotulus finish`.
- An icon in the system tray, where a StatusNotifier host shows one. A click finishes the scroll. Its menu has Stop scroll and Discard it, which keeps nothing. Set `scroll.tray = false` to go without it. libsystemd is loaded only for this icon.

The capture's own process offers both, so they work without a shelf, and end with it. A scroll with `--no-session` has neither.

## Actions of other programs

A program offers a button for a picture with one file, `rotulus/actions/ID.json`, below `$XDG_DATA_HOME` (fallback `~/.local/share`) or a folder of `$XDG_DATA_DIRS` (fallback `/usr/local/share:/usr/share`). The first valid file for an id counts. Installing the file shows nothing: a person turns each button on in the settings card, or with `actions.enabled`. A program must not do that for them.

```json
{
  "schema": "rotulus/action-1",
  "id": "example-read",
  "name": "Read aloud",
  "program": "example",
  "icon": "sound",
  "argv": ["/usr/bin/example", "open"]
}
```

| Field | Meaning |
| --- | --- |
| `id` | 1 to 64 lower-case letters, digits, dots or dashes. The file is named after it. |
| `name` | The words on the button, up to 16 characters |
| `program` | Who does the work, for the settings card, up to 24 characters |
| Optional `icon` | `sound`, `send`, `open`, `edit` or `search`. Any other name gives a plain icon. |
| `argv` | 1 to 16 nonempty strings. The first is an absolute path. No shell reads them. |

The file, `argv[0]` and every folder and link on the way to them must belong to the user or root, and nobody else may be able to write to them. A file may have 64 KiB. Other fields are ignored.

`rotulus` starts `argv` with the absolute path of the picture as one more argument. The program runs in a session of its own, in `/`, with `/dev/null` as input and output and the environment that `rotulus` has. The picture is one file with the whole page. It is a PNG, and a program should also accept lossless JPEG XL. The file stays for at least five minutes, so a program that needs it longer makes a copy. A program that ends with an error within two seconds has failed, and the card says so. One that runs longer counts as started.

`rotulus actions` lists what was found, and `--json` prints one object:

```json
{"schema": "rotulus/actions-1", "actions": [{"id": "example-read", "name": "Read aloud", "program": "example", "file": "/usr/share/rotulus/actions/example-read.json", "enabled": true, "shown": true}], "refused": {}}
```

A picture shows a button for the first two ids of `actions.enabled` that are found, after Copy text, and `shown` marks them. `refused` maps each file or folder that was left out to the reason.

`rotulus actions run ID [PICTURE]` starts an action with a recent picture, by default the newest, whether the action is turned on or not. It exits 0 once the program has started, 1 if it failed within two seconds, and 2 if there is no such action or picture.

## Recognizing text

```sh
rotulus text [ID|FILE] [--lang LIST] [--provider ID/VARIANT] [--copy] [--json]
rotulus --text [--lang LIST] [--provider ID/VARIANT] [--copy] [--json]
rotulus text --providers [--provider ID/VARIANT] [--json]
rotulus text --enable [ID/VARIANT] [--lang LIST]
rotulus text --enable --provider ID/VARIANT
```

The default input is `last`. A 19-digit argument selects a recent ID. Use a path such as `./last` to disambiguate a filename. PNG and JPEG XL files of up to 32,768 by 4,000,000 pixels are accepted, and one call reads the whole page. For JPEG XL the reader gets a temporary PNG under `$XDG_RUNTIME_DIR` (or the cache directory) that is removed afterwards, and `image.sha256` is that of the given file. `rotulus --text` accepts the usual region, save and notification options. It retains the picture and replaces the usual path or item output with recognition output. In this mode `capture.copy` has no effect. A bare `--copy` copies the recognized UTF-8 text using `wl-copy` and still prints output.

Plain output is the provider's text followed by a newline. `--json` prints the complete [text-recognition/1 result](../providers/CONTRACT.md), including any additional provider metadata. Warnings go to standard error, including on a cache hit. Each recent item stores a separate JSON file for each provider, variant, PNG SHA-256 and ordered list of requested languages. Reuse requires a valid result matching the request and image dimensions. Reading a standalone file creates no sidecar.

`--lang ja,zh-Hant,ko` and `--provider ppocr/small` override settings for one invocation. Tags match exactly apart from case. The first free local reader in discovery order that is ready and knows every requested language reads the picture. If no reader knows them all, the first language is required, the others are kept as far as the reader knows them, and standard error names each omission. If no language is requested, by option or in settings, the language of the system (`LC_ALL`, `LC_MESSAGES` or `LANG`) and English are requested as far as readers know them. A pinned provider restricts selection to that variant. Only a pin in settings or `--provider` permits a network offer. Standard error identifies the declared destination before sending the picture.

If a reader that comes earlier only lacks its download, the result has a `suggested` object with its `provider`, `variant` and `download_bytes`. Standard error says so too unless `text.ask_download` is false.

`--providers` reports variants, languages, state, download size, license and network declarations. The shelf and plain `--providers` and `--enable` output round downloads to whole decimal units (bytes, kB, MB or GB). JSON retains the exact `download_bytes` count. In JSON, `providers` is an array of entries with `id`, `name` and `offers`. Each offer includes a `state` and optional `reason`. Network offers without a pin are `unchecked`. Externally managed offers may omit size and license. The `refused` object maps rejected paths to reasons. `selected` holds the `provider` and `variant` that a reading without further options uses now, or null if none is ready.

Recognition never downloads models. With no argument, `--enable` takes the first reader for the languages, ready or not. An explicit variant overrides the configured languages for enablement. Size and license precede progress on standard error. A provider has 60 seconds for a request, and for recognition 10 seconds more for every million pixels and up to 60 seconds for a reported initial loading phase. Falling back to another offer is a new request. A captured picture remains available after a recognition failure.

A reading exits 0 when it has a result, also if the picture holds no text (`"text": ""`). Otherwise it exits with one of these, and with `--json` it prints one line `{"schema":"rotulus/error-1","error":{"reason":...,"message":...}}` on standard output:

| Exit | `reason` | Meaning |
| --- | --- | --- |
| 2 | `bad-input` | The picture cannot be read. Wrong options also exit 2, without a record. |
| 3 | `not-ready` | The reader has to be enabled. `provider`, `variant` and `download_bytes` name it. |
| 3 | `unsupported-language` | No reader knows the `languages`. |
| 3 | `no-reader` | No free local reader is installed, or not the pinned one. |
| 4 | `failed`, `timeout` | The reader failed or took too long, or the picture changed meanwhile. |

If the text cannot be copied, a reading exits 4 after printing its result. SIGINT or SIGTERM stops the provider and exits 130 with nothing on standard output. Programs may rely on these fields of a result: `schema`, `image`, `provider`, `requested`, `text`, `warnings`, and in `spans` the `kind`, `range`, `polygon`, `direction` and `confidence`.

## What a scroll follows

A region may hold more than what scrolls: a sidebar, a scrolling box inside a window, or another output. The capture finds the parts that scroll, follows each by itself and draws it at full length in the first view of the region. What stands still beside a part stays whole at the top, and below it each column goes on in the colour that fills most of it. A bar across the bottom of the region moves to the bottom of the picture. Where a column has no such colour, the picture is transparent.

Up to eight parts can scroll, one after the other or at the same time. Two movements show what scrolls, or one if no other follows. A region across several outputs has a part for each of them from the start. The parts are laid out by themselves, so a window that lies across two outputs is in line only if both halves could be followed. If several parts scroll, a break is marked by a bar as wide as its part, and strips can then contain one. A second scrolling area inside a page that already scrolls as a whole is not followed.

## Break Bars (`--marks` / `--no-marks`)

By default, the finished picture stacks parts that could not be joined, with an opaque break bar between them. The bar scales with the output. It contains a Data Matrix code and, where space permits, a text label. Pictures less than 80 pixels wide use a pattern alone.

Pass `--no-marks` or set `marks = false` to omit the bars. `rotulus unmark IMAGE -o OUT` removes bars whose codes it can verify. It leaves pattern-only bars in place.

## Overlays on a Window

Bars, notifications, launchers and other layer-shell surfaces are part of a picture by default. With `--layers exclude` or `capture.layers = "exclude"`, pictures and scrolls show the window beneath them. `--layers` overrides the setting for one capture. This needs Hyprland with `hyprland-workspace-image-capture-source-v1`, which `rotulus doctor` lists.

Every record says what happened in `layers`: `excluded` means that no layer-shell surface is in the picture, and `included` that the picture shows the screen. `exclude` is a wish, and the capture goes ahead either way:

- Where opaque windows of one workspace fill the region, the picture is that of the windows, however much covers them.
- Where they do not, a single picture shows the windows laid over the screen, unless an overlay lies on a part without an opaque window. A scroll shows the screen.
- A pinned window or an open special workspace in the region, an output in HDR and other compositors give the screen.

Windows that forbid screen sharing stay hidden. During a scroll, a frame that windows no longer fill is skipped. The windows include neither the pointer nor what Hyprland draws itself, such as its own notifications. If one of those lies on a part without an opaque window, it can be in a picture marked `excluded`. The pile, the Stop button and the border of a scroll stay out in every case.

## Global Session Protocol (`rotulus/session-1`)

Every scroll capture (detached toggle, `--foreground`, or `--duration`, unless `--no-session` is passed) claims a single global session under `$XDG_RUNTIME_DIR/rotulus/` (fallback `/tmp/rotulus-<uid>/`, verified owned by the current user with `0700` permissions and no symlinks):

- `session.lock`: advisory `flock(2)` lock coordinating atomic claims, phase updates, reads, signaling, stale cleanup, and releases.
- `session.json`: atomically written (`temp` + `rename(2)`) session metadata:

```json
{"schema": "rotulus/session-1", "pid": 12345, "phase": "capturing", "geometry": "100,200 800x600", "started_at": 1800000000000, "starttime": 100000, "layers": "included"}
```

- `layers` appears with the phase `"capturing"`, see [overlays](#overlays-on-a-window).

- `starttime` records `/proc/<pid>/stat` field 22 so recycled PIDs are detected as stale and never signaled. Legacy records without `starttime` remain readable, and unknown additive keys are ignored.
- `session.pid`: atomically written `<pid>\n` kept in sync for compatibility. If only `session.pid` exists with a live PID, `status`, `finish`, `cancel`, and toggle `scroll` treat it as an active `"capturing"` session with `geometry: null`.
- Phases transition from `"selecting"` (during interactive selection, `geometry: null`) or `"starting"` (when `--geometry` is provided) to `"capturing"` (once the initial frame is captured) and `"assembling"` (once the capture loop exits without cancellation).
- Stale records naming dead, zombie, or reused PIDs are removed automatically, as is a `session.json` that cannot be parsed. The `session.pid` beside such a record is removed with it and never trusted. On exit, a process only unlinks `session.json` and `session.pid` entries that still record its own PID and start time.
- Without a specified region, the default command sends the same `SIGUSR1` as `finish` to any live session. During selection this cancels the unfinished selection. During assembly it lets the write finish. Neither opens another selector. A stale record is cleared and selection proceeds. An error checking or signaling the session exits 2.
- Detached `rotulus scroll` finishes any live global session with `SIGUSR1` and exits `0`; when idle, it forks, redirects the detached child's `stdin`, `stdout`, and `stderr` to `/dev/null`, and waits for the child to claim the session before exiting `0`.

## Foreground Signal Protocol (`scroll --foreground`)

When invoked with `scroll --foreground`:

- The process participates in the global session protocol unless `--no-session` is passed.
- If `--ready-file FILE` is supplied, any pre-existing file at `FILE` is unlinked as soon as the session is claimed, before a region is selected. `FILE` is created atomically immediately after the initial unscrolled frame is captured, and removed when capturing ends. Its first line is `ready` and the second `layers=excluded` or `layers=included`, see [overlays](#overlays-on-a-window). Later versions may add lines. If it cannot be removed at the start or created, the command exits `2` without a picture. A killed process leaves it behind until the next capture.
- Signal handlers remain active until all outputs finish writing:
  - `SIGUSR1` finishes capture cleanly, writes optional strips, the archive image, and optional result JSON, and exits `0` (or `4` if a late capture error occurred). Repeated `SIGUSR1` signals while finishing are idempotent.
  - `SIGTERM` or `SIGINT` cancels capture cleanly (aborting in-progress PNG/JPEG XL writes before replacing any target path), removes any partial strips and auto-reserved output files (a set of strips that is complete stays) while preserving untouched pre-existing explicit `-o` and `--result-json` files, and exits `130`.

## Strip Output (`--strips-dir DIR`)

When `--strips-dir DIR` is given on `shot` or `scroll`:

- `--strip-max-height PIXELS` must be at least `64` (default `2400`).
- Strips are written **before** the archive picture so OCR consumers do not wait on slow JPEG XL encoding of long pages.
- Captured parts are passed as explicit `keep` ranges, so strips never contain a break bar.
- Each strip is an ordered lossless PNG (`strip-0001.png`, `strip-0002.png`, ...) with height `<= strip_max_height`, cut at quiet rows (`cut_kind = "blank_row"`), falling back to a small vertical overlap (`cut_kind = "overlap"`), with `cut_kind = "end"` on the final strip.
- Immediately after all strip PNGs finish and before the archive picture begins encoding, `rotulus` atomically writes `DIR/strips.json` (`rotulus/strips-1`) containing `width`, `height`, `unseen`, `parts`, `gaps`, `strips` (and `error` when incomplete). Waiting readers may begin OCR as soon as `strips.json` appears while `--result-json` remains the final atomic completion marker written after the archive picture finishes. A set that is complete stays, also when the picture then fails or the capture is cancelled. Captures that write to one folder take turns, and the last one stays.

## Missing-Content Gaps (`gaps[]`)

Every entry in `gaps[]` represents an **unrecovered content gap**:

- `after_y`: the 0-indexed row of the last captured row above the break in the finished picture.
- `reason`: gap reason string (such as `"tracking-lost"`).
- `rejected_frames`: frames that could not be placed before capture resumed (or ended).
- `mark_y`: first row of the drawn break bar in the finished picture (`0` when no bar was drawn).
- `mark_height`: height in pixels of the drawn break bar (`0` when no bar was drawn).

Transient unplaced frames that later rejoin earlier content continuously are counted in `capture.rejected_frames` (`capture.lost`), not in `gaps[]`.

## Result Record (`--json` / `--result-json FILE`)

Use `--json` with file-output `shot` or synchronous `scroll` (`--foreground` or `--duration`). It cannot share stdout with `-o -`. Detached captures redirect stdout to `/dev/null`, so they refuse `-o -`. Use `--result-json FILE` for their record.

The emitted `rotulus/capture-1` JSON object looks like this, with the list of strips shortened:

```json
{
  "schema": "rotulus/capture-1",
  "path": "/path/to/archive.jxl",
  "format": "jxl",
  "geometry": "120,80 900x600",
  "layers": "included",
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
- `layers` says whether [overlays](#overlays-on-a-window) were kept out.
- `unseen` is `true` when the finished picture contains transparent unseen areas and `false` otherwise.
- `parts` lists each continuous captured piece in order with its position (`x`, `y`), size (`width`, `height`), and `averaged` flag (`true` when approximate matching averaged sightings in that part).
- `capture` is included on `scroll` results and omitted on `shot` results. `sticky_top` and `sticky_bottom` are kept as compatibility zeroes superseded by `fixed_cells`. Existing counter names retain their meanings alongside the engine counters (`frames`, `same`, `exact`, `approximate`, `lost`, `fixed_cells`, `memory_bytes`, `spilled_bytes`).
- `gaps` is always present (`[]` when no content was lost). `strips` is always present (`[]` when `--strips-dir` was not requested).
- `error` is present only when a late capture error ended the run early (exit status `4`), as `{"code": "<status>", "message": "<reason>"}` (status codes include `no-space`, `io-error`, `no-memory`, `overflow`, `wayland-error`, `unsupported`).
- `--result-json FILE` writes this object atomically via temporary file and `rename(2)` as the final completion step after both strips and the archive image finish.

## Static Library (`librotulus.a` / `rotulus.pc`)

`librotulus.a` exposes only the C11/C++26 public symbols declared in `include/rotulus/*.h`, hiding all internal engine helpers and Wayland protocol `*_interface` symbols so Wayland consumers can link their own protocol bindings without symbol collisions. Its `rotulus.pc` requires only `wayland-client`, `libpng`, `liblz4`, `titellus-convert` (which is installed with titellus), and `-lm` (zero `umber`, `umber-shell`, or `SDL3` dependencies), and headless consumers using only picture/mark I/O do not need `wayland-client`: link with `-Wl,--as-needed` to leave it out.
