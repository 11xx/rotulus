# Local text recognition

A provider consists of an executable and one UTF-8 JSON manifest. Consumers
select an offer. Only the program knows where its models live. The wire
format is language independent. See [provider/1](provider.schema.json) and
[text-recognition/1](text-recognition.schema.json) for the message shapes.

## Discovery and consent

Install a file ending in `.json` under `$XDG_AI_HOME/providers` (default
`~/.local/ai/providers`), then search `ai/providers` under the XDG data home
and each XDG data directory. Inside each directory use filename order.
The first valid manifest for each id wins. Names and paths are case sensitive.
Each (method, variant) pair is unique within a provider. Include the default
offer first. Use absolute paths for the executable, manifests and images.
Every directory, link and final regular file must belong to the user or root.
Check every link target recursively and launch argv[0] as written. Files and
directories must deny world writes. Group writes require the user's primary
group with no other primary or supplementary member. A manifest
is limited to 256 KiB. Use trusted programs only. This is a declaration
of behavior, with no sandbox enforcement.

```json
{"schema":"provider/1","id":"example","name":"Example","argv":["/opt/example/reader"],"offers":[{"method":"text-recognition/1","variant":"book","network":"none","billing":"free","inputs":["image/png"],"languages":["en"],"features":[]}]}
```

Execute argv directly, with the following arguments appended. No shell or
PATH lookup is involved. Only free offers qualify. For an offer sending data
off the machine, replace `none` with the destination and what is sent.
Display this declaration before the user explicitly pins `id/variant` in
settings. Automatic selection is local only. Reject unknown manifest versions
and malformed offers. A manifest may mix methods (name/major) and billing
strings. Select only free offers of the exact requested method and version.
The checker skips other methods, non-free offers and offers without PNG input.
The first matching PNG offer that is ready serves an unpinned request. It
has to cover every requested language in both manifest and installed coverage.
If none is ready, name the first matching offer to the user. A pin fixes both
provider and variant. For downloadable assets include `license` (SPDX expression)
and `download_bytes` (cold install). Externally managed assets may omit both.

## Lifecycle

* `status text-recognition/1 book` prints one object, e.g. `{"state":"ready"}`.
  Other states are `not-enabled`, `damaged` and `unavailable`, with a
  `reason` string. Optional `languages` describes installed coverage.
* `enable text-recognition/1 book` is explicit and repeatable. It may
  download assets. Flush progress records such as
  `{"stage":"download","done":0,"total":1024,"license":"MIT"}` (bytes
  per file), then one status object and exit. An external dependency may
  need installation by the user.
* `serve` reads one request at a time until EOF. Keep a warm engine across
  requests. Never download in this mode. Answer `not-enabled` for a variant
  that is not ready, because clients may skip `status`. Closing stdin allows the active
  call to finish. A caller can always terminate the process.

Use one compact UTF-8 JSON object per line on standard input and output.
Flush after every line. Reserve stderr for diagnostics without image content
or personal paths. Reject duplicate keys. Limit requests to 64 KiB, responses
including progress to 8 MiB and 4096 records per call. Include the newline
in these sizes. Serve uses JSON-RPC 2.0 with unique string ids. No batches.
Progress and cancellation are optional notifications. Answer every connected
call exactly once with either result or error. Cancellation may race success.
A disconnect, timeout or protocol violation leaves the outcome unknown.
Never retry automatically.

```jsonl
{"jsonrpc":"2.0","id":"1","method":"text-recognition/1","params":{"variant":"book","input":{"path":"/input.png","media_type":"image/png","sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},"languages":["en"],"require":[]}}
{"jsonrpc":"2.0","method":"progress","params":{"id":"1","stage":"loading","done":1,"total":2}}
{"jsonrpc":"2.0","method":"$/cancelRequest","params":{"id":"1"}}
{"jsonrpc":"2.0","id":"1","error":{"code":-32000,"message":"Cancelled","data":{"reason":"cancelled"}}}
```

Prefer a regular file whose name ends in `.png`, since some tools check it.
Keep input bytes stable until completion. Verify the file SHA-256 (lowercase
hex) before recognition. `languages` lists required BCP 47 tags. Match tags
case insensitively and exactly, without silently dropping a script subtag.
An empty list leaves the choice to the provider. Reject unsupported languages,
unmet `require` features, unknown request fields at any depth and unsupported
inputs before inference. Use standard RPC errors for malformed requests and
-32000 with an extensible reason for domain errors, e.g. `unsupported-language`,
`unsupported-requirement`, `unsupported-input`, `not-enabled` or `resource`.

## Evidence

```json
{"jsonrpc":"2.0","id":"1","result":{"schema":"text-recognition/1","image":{"sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","width":90,"height":100},"provider":{"id":"example","version":"1","variant":"book"},"requested":["en"],"text":"Read","warnings":[],"spans":[{"kind":"line","range":[0,4],"direction":"ltr","polygon":[[5,5],[70,5],[70,25],[5,25]],"confidence":0.9}]}}
```

Plain `text` in reading order (possibly empty) suffices with the required
metadata. Use the original image dimensions. Echo `requested` unchanged.
Where known include `provider.assets_sha256` (asset manifest digest), `used`
languages, `markdown` and `spans`. Ignore additive result metadata. Change
method version for changes in meaning. Keep results alongside predecessors.

A span refers to a nonempty half-open UTF-8 byte range in unchanged text.
Kinds are `line`, `word`, `grapheme` and `ruby`. Ruby adds a required
`reading` to the base range. Its polygon locates the annotation. Optional
fields are `lang`, `direction` (ltr, rtl, ttb or btt), provider-local
`confidence` in [0,1] and `polygon`, at least three [x,y] points in original
pixels from top left, x right and y down. Order vertical Japanese columns
right to left. Omit unobserved evidence. Put reasons for doubt in `warnings`.

`line-polygons` requires polygon-bearing line spans in text order covering
every nonblank line. `word-polygons` requires observed word spans with
polygons. `scores` promises confidence on the provider's recognized units.
`markdown` requires the corresponding string. `ruby` requests readings where
present. Other feature names require agreement between consumer and provider.

## Minimal provider

Save this executable at the path in the example manifest. It demonstrates an
empty recognition result on PNG input. Replace the empty string with recognized
text. Run `provider-check /absolute/path/to/example.json` to exercise ready
offers on synthetic input. The check never enables a provider. Passing an
explicit manifest authorizes the test requests to its declared destination.

```python
#!/usr/bin/python3
import hashlib, json, struct, sys
from pathlib import Path

def check(condition):
    if not condition:
        raise ValueError()

def read(q):
    p = q["params"]
    f = p["input"]
    check(set(q) == {"jsonrpc", "id", "method", "params"} and q["jsonrpc"] == "2.0")
    check(q["method"] == "text-recognition/1" and p["variant"] == "book")
    check(set(p) == {"variant", "input", "languages", "require"})
    check(set(f) == {"path", "media_type", "sha256"} and f["media_type"] == "image/png")
    check(not p["require"] and {s.lower() for s in p["languages"]} <= {"en"})
    check(Path(f["path"]).is_absolute())
    data = Path(f["path"]).read_bytes()
    check(hashlib.sha256(data).hexdigest() == f["sha256"])
    check(data.startswith(b"\x89PNG\r\n\x1a\n"))
    w, h = struct.unpack(">II", data[16:24])
    return dict(schema=q["method"], image=dict(width=w, height=h, sha256=f["sha256"]),
                provider=dict(id="example", version="1", variant="book"),
                requested=p["languages"], text="", warnings=[])

if sys.argv[1] in ("status", "enable"):
    print('{"state":"ready"}')
    sys.exit()
for line in sys.stdin:
    q = json.loads(line)
    if q.get("method") == "$/cancelRequest":
        continue
    reply = dict(jsonrpc="2.0", id=q["id"])
    try:
        reply["result"] = read(q)
    except (OSError, KeyError, ValueError, TypeError, struct.error):
        reply["error"] = dict(code=-32602, message="Invalid or unsupported request")
    print(json.dumps(reply), flush=True)
```

## C client

Build `provider_client.c` and `wire.c` with Jansson, libcrypto and pthreads.
Pass a JSON object to discovery or manifest loading for refused paths and
their reasons, or NULL to ignore them. Select, then open the chosen mode. Status and enable start immediately.
For serve, submit params with `provider_call`. Keep the JSON tree immutable
through the call. Before the first request, `provider_allow_loading` can
reserve extra milliseconds for one loading phase. The first `loading`
progress record starts the phase. The next different stage ends it and
returns unused time. Repeated progress cannot renew the allowance.
While `provider_step` returns `PROVIDER_PENDING`, call
`provider_prepare_poll` for the descriptor and timeout, poll, and step again.
On `PROVIDER_REPLY`, take the terminal object with `provider_take`. Reuse a
healthy serve session. Call `provider_finish` to send EOF, or `provider_cancel`
to request cancellation with a 250 ms grace period. Close every session.
All transport failures and cancellation retire the session.

## Bundled offers

Build with a C11 compiler, Jansson, libpng, OpenSSL and libarchive on Linux.
The PP-OCR provider uses the [pinned file table](assets.c) and loads the
Linux x86-64 ONNX Runtime C API via dlopen. The [MIT-licensed API header](vendor/LICENSE)
comes from the same Microsoft release archive as the runtime.
Model revisions, URLs, sizes, hashes and licences are in that table.
Language coverage follows [RapidOCR routes](https://github.com/RapidAI/RapidOCR/blob/v3.10.0/python/rapidocr/default_models.yaml)
and [PaddleOCR multilingual packs](https://github.com/PaddlePaddle/PaddleOCR/blob/main/docs/version3.x/algorithm/PP-OCRv5/PP-OCRv5_multi_languages.en.md).
Tiny reads Chinese and Latin text. Small also reads Japanese. Korean,
Cyrillic and Greek pair the tiny detector with a script-specific recognizer.
The provider reads noninterlaced PNGs up to 32768 by 4000000 pixels in
overlapping strips. It targets horizontal screen text and warns on detected
vertical lines. It handles simple two-column pages with a clear gutter.

Enable uses curl and a writer lock in `$XDG_DATA_HOME/rotulus/text`
(default `~/.local/share/rotulus/text`). Each immutable file becomes visible
by rename after verification. A note beside each file holds the inode, size
and times it was verified with, and any change to them verifies it again. Readiness requires the entire pinned set.
Repeat enable to restart an interrupted file and reuse verified files.
Tesseract reads installed language packs from the system program, with one
thread for each of up to eight processes. Pages above 3048 rows are cut into
pieces at empty rows, or with an overlap where there are none, so columns
beside each other are read piece by piece. If the answer for a very long page
would exceed the limit, a bundled provider leaves out word spans, then line
spans, and warns with `positions-omitted`. Refresh
its discovery manifest after package changes with `make -C providers manifests`.
No Python is needed to run either provider.

Run `make check` offline with Python 3 and jsonschema available. The separate `make accuracy` target downloads
the models and a disposable Python reference environment using uv. It needs
DejaVu Sans, DejaVu Sans Mono and Noto Sans CJK fonts. It compares literal
Unicode character error rates, including whitespace, on the same generated
images. The allowed excess over RapidOCR is 0.3 percentage points per group.
