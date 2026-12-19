# Changelog

Versions are `0.x` until the roadmap's 1.0 criteria are met (see
`ROADMAP_STATUS_UPDATED.md`). Newest first.

## v0.026.0 - 2026-12-16

The AI director for the stickman example: a topic goes in, a narrated film comes out. **The interpreter is
unchanged** (no C changes; requires v0.025.0): this release is `examples/stickman`, its tests and fuzzer, and CI.

### Examples
- `examples/stickman` gains `llm.kh` (Anthropic, OpenAI, Groq, Ollama and any OpenAI-compatible server through
  `http_request`; retries on 429/5xx/network errors; the key lives only in a header and is never printed or put in an
  error message), `director.kh` (prompt generated from the project schema, JSON extraction from fenced or chatty
  replies, validation with feedback and up to N retries, deterministic offline template as the fallback so a render
  never depends on the network) and `project.kh` (the JSON project format and `project_check()`).
- `project_check()` treats every reply as hostile: wrong shapes are rejected with precise messages, safe repairs (unknown
  theme or prop, quoted numbers, over-long text, control characters) are applied and reported, and hard limits hold for
  any project (12 scenes, 80 steps, 8 props per scene, 220 characters per sentence, 6000 spoken characters, positions
  inside the frame, 1 MB per file). The topic reaches the model wrapped in markers and labelled as subject matter.
- Scenes: four themes (day; sunset; night with stars and a cratered moon, a light figure and lit windows; snow with
  falling flakes), six props (tree, pine, house, rock, bush, flower), fades through black between scenes, a title that
  fades out, and per-scene layers painted once and cached. `render_setup()` now takes the scene list.
- `main.kh` is now a command line: `make "topic"`, `director "topic"`, `render [project.json]`, `audio`, `preview T`,
  with `--seconds --lang --tone --llm --attempts --offline --strict`. A project can be edited by hand between
  `director` and `render`.

### Tests
- New `tests/test_director.kh` (177 checks, no network and no key): text and number cleaning, every accepted shape,
  repair and rejection rule of `project_check()`, scene flattening and fade maths, project file loading (missing, empty,
  invalid, over 1 MB), JSON extraction from fenced and chatty replies, prompt contents, the offline template with hostile
  and Urdu topics, provider configuration with a faked environment, request bodies and headers for all five providers,
  response and error parsing for both API shapes, themes (night darker than day, props change pixels, fades, layer cache)
  and the whole offline path from topic to soundtrack. `tests/test_stickman.kh` (69) is updated for the new API.
- New `tests/fuzz/fuzz_director.kh [seed] [iterations]`: random, mutated and hostile replies into `project_check()`
  and `director_extract_json()`. The contract: nothing crashes or hangs; every accepted project obeys every limit
  and survives `project_segments()` + `timeline_build()`; every rejection explains itself. 60,000 replies over three
  seeds, about 36 % accepted, plus a run under ASan + UBSan: no violation. Wired into CI.
- End-to-end, run here against a mock server that spoke the Anthropic and OpenAI shapes: a topic became a 4-scene
  film with espeak narration (31.7 s, h264 + AAC); an invalid first reply was retried with the exact errors; a rejected
  key produced the provider's message and no key; an unreachable server fell back to the template. No real model
  or paid API was called, so how well a real model follows the prompt is unproven.

### Known limits
- The default model names (`claude-sonnet-5-5`, `gpt-4o-mini`, `llama-3.3-70b-versatile`, `llama3.2`) are placeholders:
  set the one you have with `STICKMAN_LLM` or `STICKMAN_LLM_MODEL`.
- No Urdu shaping or Urdu voice yet, no word-level caption timing (phase 6).

## v0.025.0 - 2026-12-16

Native audio: float buffers, synthesis, mixing, effects and WAV files (`src/audio_lib.c`, documented in
`docs/audio.md`), and a narrated, scored version of the stickman example. Requires v0.024.0. Nothing existing
changes.

### New builtins (20)
- Buffers: `audio_new`, `audio_free`, `audio_copy`, `audio_info`, `audio_peak`, `audio_rms`, `audio_samples`.
  Mono or stereo float32, 8 to 192 kHz; limits of 48 M samples per buffer, 160 M in total and 256 buffers.
- Synthesis: `audio_tone` (sine, square, saw, triangle, exponential pitch sweeps, attack/release, pan) and
  `audio_noise` (white, pink, brown, low-pass sweeps, high-pass, seeded so renders are reproducible).
- Mixing and shaping: `audio_mix`, `audio_gain`, `audio_fade`, `audio_envelope` (gain curves for ducking),
  `audio_normalize`, `audio_lowpass`, `audio_highpass`, `audio_echo`, `audio_resample`.
- Files: `audio_load` (PCM 8/16/24/32-bit and float WAV; every size field is bounds-checked, so truncated and
  lying headers give `nil`) and `audio_save` (16-bit PCM or 32-bit float).

### Tests
- New suite `tests/suites/audio.kh` (83 checks): tone frequency by zero-crossing count, waveform RMS values,
  attack/release shape, placement and clipping, noise statistics and seeding, mixing, pan and channel
  conversion, fade, envelope, normalise, filters and echo against known signals, resampling pitch, WAV round
  trips (16-bit within one step, float exact), a 24-bit file made by ffmpeg, 12 hostile-header cases, and 400
  create/free cycles to prove memory and slots are released.
- New `tests/fuzz/fuzz_audio.kh [seed] [iterations]`: random extreme and mistyped calls to every function plus
  truncated, bit-flipped and header-mutated WAV files fed to `audio_load`. Run before release with 6 seeds
  under ASan + UBSan (`-fno-sanitize-recover`): clean. Wired into CI next to the canvas fuzzer.
- New `tests/test_stickman.kh` (69 checks): narration lengthening segments, footstep times from the gait,
  voice config and cache keys, the espeak engine, soundtrack mixing, frame rendering, caption wrapping, and an
  ffmpeg segment/concat/mux round trip. Checks that need espeak-ng, a system font or ffmpeg are skipped when
  those are missing.

### Examples
- `examples/stickman` is now a narrated film: `say` segments are spoken, the segment grows to fit the speech and
  the sentence becomes a word-wrapped caption; the mouth opens with the voice level (`audio_rms`); footsteps
  fall on the gait's foot strikes; take-off whoosh and landing thud; a generated Am-F-C-G music bed that ducks
  under the voice; everything mixed, normalised and muxed as AAC. Voice engines: espeak-ng, macOS `say`,
  Windows System.Speech, edge-tts, OpenAI and ElevenLabs, chosen with `STICKMAN_VOICE`, with an on-disk cache so
  re-renders are free. The 23 s demo renders in about 20 s.
- The espeak, OpenAI and ElevenLabs paths were run here (the two web engines against a mock server that verified
  the method, URL, auth headers and JSON body, and the mp3/24 kHz responses). `say`, `sapi` and `edge` were not
  run, and no live API was called.

### Known limits
- No speech recognition, so no word-level caption timing yet; no Urdu shaping (phase 6).
- `audio_load` reads WAV only; use ffmpeg through `exec` for other formats.
- Windows: compile-checked only for the new C file, as before.

## v0.024.0 - 2026-12-16

Native 2D canvas: anti-aliased drawing, alpha compositing, sprites, effects and TrueType text for `vision_*`
images (`src/canvas_lib.c`, documented in `docs/canvas.md`). Requires v0.023.0. Nothing existing changes:
`vision_draw_*` keeps working; the new functions are all `canvas_*`.

### New builtins (26)
- Shapes: `canvas_line`, `canvas_polyline` (round joins, no double-blending), `canvas_bezier`, `canvas_circle`,
  `canvas_ring`, `canvas_ellipse`, `canvas_rect`, `canvas_rrect`, `canvas_polygon` (non-zero winding, 8x
  vertical sub-sampling with exact horizontal coverage). Optional alpha on every colour.
- Fills: `canvas_clear`, `canvas_gradient` (any angle), `canvas_radial`.
- Images: `canvas_blit`, `canvas_draw_image` (scale, rotate, flip, pivot, opacity, bilinear sampling with an exact
  anti-aliased outline), `canvas_copy`, `canvas_copy_into`, `canvas_convert`.
- Effects: `canvas_blur` (premultiplied-alpha Gaussian approximation), `canvas_grade`, `canvas_grain`,
  `canvas_vignette`.
- Text: `canvas_font_load`, `canvas_font_free`, `canvas_text`, `canvas_text_width`, `canvas_font_metrics`, backed by the
  vendored `stb_truetype.h` v1.28 (public domain / MIT). UTF-8, newlines, sub-pixel positioning, `kern` kerning.
- Works on 1, 2, 3 and 4 channel images; RGBA uses a proper "source over" operator.

### Tests
- New suite `tests/suites/canvas.kh` (80 checks; text checks are skipped when no system TrueType font exists):
  coverage is verified against analytic areas (circle, ring, ellipse, rounded rectangle, triangle, all within
  0.5 to 1.5 %), exact pixel edges for rectangles, lines and scaled sprites, alpha maths on RGB and RGBA,
  gradients, blit clipping, blur energy conservation, grade/vignette/grain, and text measuring and drawing.
- New `tests/fuzz/fuzz_canvas.kh [seed] [iterations]`: random calls with extreme, tiny, huge, non-finite and
  mistyped arguments to every function. Wired into CI (Linux/macOS, Windows, and the ASan + UBSan job with
  `-fno-sanitize-recover`). Run before release with 4 seeds x 6000 calls under ASan + UBSan: clean. A review pass
  fixed unchecked double-to-int casts (`canvas_convert`, `canvas_gradient`, `canvas_blit`, `canvas_text`) and the
  fuzzer found one more, a signed overflow in `canvas_grain`'s seed arithmetic.

### Examples
- `examples/stickman` now renders with the native canvas at the final 1280x720 size (no supersampling): gradient
  sky with sun glow, blurred far hills, translucent clouds, soft shadows, real-font captions in rounded boxes,
  vignette and film grain. Static layers are painted once and reused (`canvas_copy_into`, `canvas_blit`).
  Frames are saved as BMP (about 30x faster than PNG) and encoded in 96-frame segments that are joined with
  ffmpeg's concat demuxer, so temporary disk use stays below ~270 MB for any length. The 16 s demo now renders in
  14 s (was 55 s) and is 0.6 MB (was 0.5 MB at lower quality).

### Known limits
- No complex-script shaping: Urdu/Arabic text is drawn in isolated letter forms (planned next, together with
  bidirectional layout). OpenType `GPOS` kerning is ignored.
- `canvas_draw_image` does not mip-map: shrinking a sprite by more than about 2x aliases.
- The Windows build is compile-checked only for the new files, as before.

## v0.023.0 - 2026-12-11

Language and runtime additions needed to build real tools (video, audio, file pipelines) in Kosh itself.
The first user is `examples/stickman`, a stickman animation engine written in pure Kosh that renders
frames with `vision_*` and encodes an MP4 through ffmpeg. Requires v0.022.0. Nothing here changes the
behaviour of existing programs: `len()` and `substring()` still count bytes.

### Language
- **Compound assignment**: `+=  -=  *=  /=  %=` on variables, `a[i]`, `m["k"]` and `obj.attr`. Desugared in
  the parser to `target = target <op> value`; the target is copied, so it must be free of side effects
  (`f() += 1` is a syntax error with a clear message).
- **Power operator `**`**: right associative, binds tighter than unary minus on its left
  (`-2 ** 2 == -4`, `2 ** 3 ** 2 == 512`, `2 ** -1 == 0.5`); compiles to the existing `pow()` builtin.

### New builtins
- `exec(argv [, opts])`: run a program without a shell (`exec(["ffmpeg", "-i", "a b.mp4", "o.gif"])`).
  Options `timeout_s` (exact, default 600), `max_bytes`, `stdin`. Returns `{ok, code, stdout, stderr, error}`.
  Built on the hardened process runner already used by `ssh_client`; `kt_spawn` gained a configurable
  grace period so `exec` timeouts are exact while the HTTP/FTP/SMTP callers keep their +5 s.
- `http_download(url, path [, opts])`: binary-safe download to a file (HTTP responses with NUL bytes can
  not be returned as Kosh strings). Writes `path.part` and renames on success, so a failed or 404 download
  never leaves a file at `path`. Supports `method`, `headers`, `body`, `timeout_s`, `max_bytes`; follows up
  to 5 http/https redirects; URL and headers travel to curl on stdin, as for every other request.
- UTF-8 text: `utf8_len`, `utf8_substring`, `chars`, `ord`, `chr`, `utf8_valid`. Malformed bytes count as one
  character each, so none of them can hang or read past the end of a string.
- Files: `list_dir` (sorted), `make_dir` (mkdir -p), `is_dir`, `file_size`, `copy_file`, `rename_file`.
- Binary files: `read_bytes(path [, offset, count])` (max 32 MB per call) and `write_bytes(path, array [, append])`.
- New module `src/ext_lib.c`. See `docs/language-extensions.md`.

### Tests and tooling
- New suite `tests/suites/language_ext.kh` (47 checks: every operator form, precedence, UTF-8 with Arabic-script
  and emoji text, filesystem and binary round trips, `exec` success / failure / missing program), wired into
  `tests/run_all.kh`.
- `packages/registry.json` regenerated: it had been stale since the WebSocket / MQTT commit, so
  `python tools/gen_registry.py --check` failed on a clean checkout.
- `examples/stickman/`: rig with forward kinematics, six actions with cross-fades, a timeline builder, scene
  and caption drawing, and the ffmpeg encoder; 16 s / 385 frames render in about 55 s.

### Known limits
- No audio, TTF fonts or Urdu text shaping yet; `vision_*` has no alpha blending or anti-aliasing (the
  stickman example renders at 1920x1080 and lets ffmpeg downscale to 1280x720 to hide that).
- The Windows branches of `exec` and `http_download` reuse the existing `CreateProcess` runner but were only
  compile-checked, like the other Windows code paths.

## v0.022.0 - 2026-11-26

Everything that was still open from the review: the remaining packages audited, language-level bugs
found on the way fixed, file locking, rollback protection for the signed registry, and `ftp`, `smtp` and
`ssh_client` made real (tested against real FTP, FTPS, SMTP and SSH servers). Requires v0.021.0.

### Language / VM (these affect every program)
- **Arithmetic and comparison operators did not check operand types.** `-  *  /  %`, unary `-` and
  `< <= > >=` read the number field of any value, so a string, bool, nil or array was treated as a
  number made of its pointer bits: `"a" - "b"` gave -1.5e-322, `5 / "x"` gave `inf`, `true < 3` and
  `[1] < [2]` gave `true`. They are now runtime errors. Strings can be ordered with `< <= > >=`
  (byte-wise, lexicographic): before, `"b" < "a"` depended on where the strings happened to sit in
  memory, which also made sorting strings random.
- **Map literals were built backwards in the VM**: `{"a": 1, "b": 2}` had keys `[b, a]` and `json_encode`
  wrote `b` first; a duplicate key kept its FIRST value in the VM but its last in the interpreter. Literals
  now keep source order and the last duplicate wins, as everywhere else.
- **`x = push(x, v)` was O(n)** (a full copy per call: 40,000 pushes took 12 s; 400,000 never finished).
  The compiler now recognises that statement and appends in place when the variable is the array's only
  holder (checked at run time), otherwise it copies as before, so aliases are never affected. 40,000 pushes:
  0.02 s. Every package that builds arrays in a loop got faster.
- **`test_run` returned `false` but the process still exited 0**, so CI could not see a failing assertion in
  a standalone test file. It now exits 1 (`run_all.kh` aggregates and is unaffected).
- New builtins: `file_lock(path [, timeout_ms])` / `file_unlock(path)`, `base64_encode(text)`, and the libm
  trig natives `_sin _cos _tan _asin _acos _atan _atan2` used by `math`.

### Packages audited and fixed (all reproduced live first)
- `math`: asin/acos/atan/atan2 were truncated Taylor series, up to 10% wrong (`atan(1)` = 0.8046,
  `asin(1)` = 1.40); `_norm_angle` looped forever on huge angles; `math_range(a, b, 0)` was an infinite loop
  that ate all memory; `math_factorial(-1)` = 1, `(5.5)` nonsense, big n recursed to a stack overflow;
  `math_is_prime(2.5)` was true; `asin(2)` was silently clamped; `vec3_project` onto zero, `remap` with an
  empty range crashed. All fixed (libm, domain checks return nil, iterative factorial, range cap).
- `validation`: `is_email` accepted `"a b@c.d"`, `"@x.y"`, `"a@."`, `"<script>@x.y"`; `is_numeric` accepted
  `"1,5"`, `"nan"`, `"inf"`, `"0x10"`, `"1 2"`. Both are strict now (and `is_email` does not trim). The
  package also defined a global `trim()` that shadowed the built-in program-wide (spaces only), changing how
  webi parsed headers; removed.
- `argparse`: `--key=value` was unsupported, an option swallowed the next option as its value, unknown
  options were stored as real ones, positionals were dropped, `--` produced an empty key. Fixed; the result
  has `_args` and `_errors`.
- `strings`: multi-character pad overshot the width, huge `str_repeat` exhausted memory, and the package
  redefined the built-in `str_replace` (O(n^2), program-wide).
- `collections`: `sort` was an O(n^2) insertion sort (and ordered strings wrongly because of the VM bug above);
  now a stable merge sort. `sort_by` called the key function O(n^2) times; `unique` was O(n^2); `chunk(0)`.
- `events`: the history grew without bound (one record per emit: a game loop leaked memory) - capped
  (default 1000); `ev_off` left `once` listeners behind.
- `datetime`: `dt_timer_ms` on a running timer crashed; `dt_human` of a negative number. `nlp`: tokenizer
  ignored tabs/newlines. `nn`: `accuracy` read past a shorter target. `morgos`: the request log printed
  attacker-controlled paths raw (log forging) - escaped.
- `kbrain` and `quant` are in v0.020.0; `webi`, `vision`, `ocr`, `postman`, `colors` and `tensor` were
  reviewed or covered by earlier hardening and the existing suites, with no new defects found.

### Concurrency
- `json_db.db_transaction(path, fn)`, `orm_create` and `fs_append` now hold a lock file around their
  read-modify-write: 6 processes x 25 updates lose nothing (it lost updates before). Stale locks of dead
  processes are broken; `file_unlock` never frees someone else's lock. `jdb_*` and `sql_*` names were added so
  the `json_db` and `sqlite` packages can be imported together without their `db_*` names replacing each other.
- `csv_write_opts(..., {"columns": [...]})` picks and orders the columns.

### Signed registry: rollback protection
- The `.sig` file is now `<serial> <signature>`; the serial (Unix time by default) is signed too. `kh`
  remembers the highest serial it has accepted per key and refuses a genuinely signed but OLDER registry.
  Still inactive until you configure a key (docs/SIGNING.md). Format changed from v0.021.0 (never released).

### ftp, smtp, ssh_client are real
- `ftp` (FTP, FTPS, SFTP), `smtp` and `ssh_client` run `curl` / the system `ssh` (no shell, secrets on stdin,
  never on the command line). Defaults: TLS required (a server without it is refused), certificates always
  verified (private CA via `ca_cert`), `ftp-skip-pasv-ip` against FTP bounce, header injection and bad
  addresses refused (smtp), SSH host keys strictly verified and password login not supported, atomic
  downloads, timeouts and size caps. 62 integration checks against pyftpdlib (plain and TLS) and aiosmtpd
  (STARTTLS + AUTH) and 30 against a real sshd, all also under ASan/UBSan. The SMTP test found and fixed
  a bug (curl's `crlf` option doubled every CR in an already-CRLF message).
- `grpc`, `mqtt` and `webi_socket` stay experimental placeholders that fail loudly (see docs/packages.md).

### Known limits
- Windows: the new `curl`/`ssh` runner, `file_lock` and `kh` signature code compile with mingw but were NOT
  run on Windows; test them there (`ftp`/`smtp` need `curl.exe`, `ssh_client` needs the OpenSSH client).
- `tests/test_ocr.kh` needs a build with `OCR=1` (libtesseract); it fails on the default build, as before.
- A password for `ftp`/`smtp` lives in a Kosh variable while the program runs; the config sent to curl is
  wiped after use but Kosh strings are not zeroed.

## v0.021.0 - 2026-11-25

Phase D: a signed package registry and a property fuzzer for the hardened packages. Requires
v0.020.0 (phase C).

### Signed registry (implemented, NOT active until you set a key)
- `kh` can now verify `packages/registry.json` against an Ed25519 signature
  (`packages/registry.json.sig`) and a public key compiled into `kh` (`src/kh_pubkey.h`). With a key set,
  `kh install`, `kh search` and `kh info` **refuse** a registry whose signature is missing, malformed,
  tampered with or made by another key. Before this, someone who could change a package file AND the
  registry's checksum for it (they share a repository) passed every check; there is a test that shows that
  attack succeeding in unsigned mode and failing in signed mode.
- The verifier is `src/kh_ed25519.h` (small, self-contained, constants generated by
  `tools/gen_ed25519_consts.py`). It is tested against the RFC 8032 vectors, `hashlib` SHA-512 at every
  block boundary, and ~600 cases cross-checked against Python `cryptography` (valid signatures, every kind
  of tampering, wrong keys, non-canonical `S`, garbage public keys), under ASan/UBSan.
- `tools/sign_registry.py keygen|sign|verify|check`. `keygen` refuses to put the private key inside the
  repository; `sign` refuses a key that does not match `kh_pubkey.h`; `check` (run in CI) fails if the
  registry changed after it was signed.
- **Shipped state: no key configured**, so `kh` runs in *unsigned mode* and prints
  `registry signature NOT checked` instead of pretending. Setup steps, key handling and limits (no
  rollback protection, trusts the signer) are in [docs/SIGNING.md](docs/SIGNING.md).
- A mirror can be used with `KH_REGISTRY_URL` + `KH_REGISTRY_PUBKEY` (the key override is ignored without
  `KH_REGISTRY_URL`).

### Fuzzing
- New `tests/fuzz/fuzz_packages.kh` (seeded, deterministic): csv round trips and formula protection,
  dotenv round trips, log-forging/secret-leak checks, fs sandbox containment, orm name validation, sqlite
  (bound text, param counts, multi-statement, random SQL), tensor reshape, quant, kbrain. Nine
  deliberately broken versions of the packages were each caught by it. Runs in CI, also under ASan/UBSan.

### Fixed
- `sqlite_exec/query/busy_timeout` on a closed or wrong handle returned a silent `false`/`nil`. Found by
  the fuzzer: `json_db`'s `db_open` (same name) had shadowed sqlite's, and nothing said so. They now print
  what is wrong.

### Known limits
- Column order in `csv_write` follows Kosh's map key order, which is not insertion order. Read by name.
- Not run on Windows/macOS: the new `kh` code compiles with mingw but was not executed there.

## v0.020.0 - 2026-11-24

Package security and data integrity, phase C: `sqlite`, `swagger`, `tensor` (reshape), `quant`,
`kbrain`. Every problem was reproduced on a live process first, fixed, and covered by a test.
ASan/UBSan clean. Requires v0.019.0 (phase B) to be applied first.

### New builtin
- `sqlite_busy_timeout(db, ms)`: how long to wait for another connection's lock (default now 5000 ms).

### Fixed
- **`sqlite` silent failures** (each used to report success):
  - Two statements in one call ran only the first and returned `true`. Now an error; use the new
    `db_exec_many(db, statements)` to run several in one transaction (all or nothing).
  - Fewer values than `?` placeholders bound NULL silently (`DELETE ... WHERE id = ?` with `[]` deleted
    nothing and said `true`). The count must now match exactly, and `params` must be an array.
  - Whole numbers are bound as INTEGER; an INTEGER beyond +/-2^53 is returned as an exact decimal
    string instead of a rounded number (`9007199254740993` used to come back as `...992`).
  - BLOBs are binary-safe: store with `db_blob("41004243")`, read back as `{"type":"blob","size":4,"hex":"..."}`
    (they used to be cut at the first NUL byte).
  - A query that failed half way returned the rows read so far as if it had worked. Now `nil`.
  - No busy timeout (instant "database is locked"). Default is now 5 s.
  - `db_init` printed "Initializing" but did nothing; it is now a documented no-op.
- **`swagger`**: route text is HTML-escaped (`/<script>` was inserted raw = XSS), plus a
  Content-Security-Policy meta tag that forbids scripts.
- **`tensor` reshape / sum_to_shape**: dimension product overflowed an `int` and negative dims could
  "match" (`reshape(t, [-2, -2])` on 4 elements succeeded and produced a tensor with a negative shape).
  Dims must now be whole numbers from 0 up, and the element count must fit an int.
- **`quant`**: `bits` of 0, 1, -1, 64 or 7.5, non-numeric matrices, empty rows and out-of-range
  fractions returned garbage scales or crashed with a division by zero. All public functions now validate
  and return `nil` with a message. `quant_error` handles all-zero references and shape mismatches.
- **`kbrain`**: with a learning rate too high for the data, weights silently became `nan`. Training now
  stops at the first non-finite or >1e15 weight, sets `"diverged": true`, and `predict` refuses such a
  model. `train`/`predict` validate their input.

### Behaviour changes (breaking)
- `sqlite`: multi-statement SQL, wrong param counts and non-array params are errors; big INTEGERs and
  BLOBs come back in the new forms above; failed queries return `nil`.
- `quant` and `kbrain` return `nil` on bad input instead of a plausible-looking result.

### Known limits
- sqlite TEXT values are still cut at an embedded NUL byte (a Kosh string limit); use BLOBs for binary data.
- `sqlite` and `json_db` both define `db_open`/`db_exec`-style names; import only one per program.
- Windows: the new code is plain C (sqlite is linked statically as before) but was not run there.

## v0.019.0 - 2026-11-22

Package security and data integrity, phase B: the file and data packages (`fs`, `json_db`, `orm`,
`csv_io`, `dotenv`, `logger`). Every problem was reproduced on a live process first, fixed, and
covered by a test; the new Kosh tests were also run against the old packages and fail there.
ASan/UBSan clean. The Windows build of the new natives was only compile-checked (mingw), not run.

### New builtins
- `write_file_atomic(path, content)`: writes a temp file in the same directory, flushes it to disk,
  then renames it over `path`. Returns bytes written, or `nil` on failure (never truncates `path`).
- `path_real(path [, must_exist])`: absolute path with symlinks and `..` resolved, even if the last
  component does not exist yet. `nil` if the parent is missing.
- `file_mode(path)`: permission bits (e.g. `384` = 0600), `nil` on Windows or if missing.

### Fixed
- **`dotenv` corrupted values.** It split on every `=`, so `API_KEY=abc123==` became `abc123` and a
  URL's `?sslmode=require` was cut. Now splits at the first `=`; `export KEY=...` works; double-quoted
  values support `\n \t \" \\`; single-quoted are literal; ` # comment` ends an unquoted value.
  New `load_env_strict()` refuses a `.env` readable by group/other (POSIX only).
- **`json_db`**: `db_delete` now removes the key (it used to store `nil`, so `db_has` stayed true);
  `db_save` is atomic; a corrupt file is no longer treated as empty and overwritten (`load_error`,
  `db_save` refuses). New `db_keys`.
- **`orm`**: the table name was a file path (`../x`, `/tmp/x` wrote anywhere). Names are now letters,
  digits and `_` only. New optional schema (`orm_define`) rejects missing, unknown or wrongly typed
  fields. `orm_create` reloads before saving so rows from other callers are not lost.
- **`csv_io`**: real RFC 4180 reading and writing (commas, quotes and newlines inside cells used to
  split rows); BOM skipped; short rows padded; columns are the union of all rows' keys. **Formula
  injection**: string cells starting with `= + - @` are prefixed with `'` on write (numbers are not
  touched; `csv_write_opts(..., {"formula_protection": false})` turns it off).
- **`logger`**: newlines, CR and ESC in messages and names are escaped (no forged log lines or terminal
  escapes); `password`, `api_key`, `token`, `Authorization: Bearer ...` and similar are redacted by key
  in `log_kv`/`log_map` and by pattern in free text; `logger_save` is atomic.
- **`fs`**: writes are atomic; `fs_config_set` refuses to overwrite a config it cannot parse. New
  opt-in sandbox: `fs_sandbox(root)`, `fs_sandbox_read/write/append/exists/remove` refuse `..`,
  absolute paths, drive letters, backslashes and symlinks that leave the root.

### Behaviour changes (breaking)
- `csv_write` output now uses CRLF line endings and quotes cells; string cells that start with
  `= + - @` gain a leading `'`. `csv_read` no longer trims values.
- `db_delete` really deletes; `orm_model` returns `nil` for invalid names; `fs_write`/`db_save`/
  `csv_write`/`logger_save` return `nil` (not a runtime error) when the write fails.
- `dotenv` parsing is stricter and more correct (see above).

### Known limits
- `json_db`, `orm` and `fs_append` have **no locking**: two processes saving the same file at once
  still lose one update (last writer wins). Atomic rename only guarantees the file is never half-written.
- The fs sandbox checks the path and then uses it (a race exists if an attacker can create symlinks
  inside the root while your program runs). Windows does not resolve symlinks.
- Log redaction is best-effort: an unlabelled secret in free text cannot be detected.
- `read_file`/`write_file` themselves are unchanged (still cut at the first NUL byte).

## v0.018.1 - 2026-11-18

Package security, phase A2: the HTTP client (`requests`, the `http_*` natives, `openai`, `dns`).
As before, each problem was reproduced first (most of them on a live process against a local
server), then fixed, then covered by a test that fails on the old code.

### Security
- **A request body starting with `@` uploaded a local file.** Both curl wrappers sent bodies with
  `-d`, and curl reads `-d @path` from disk: `post(url, "@/etc/passwd")` sent the file to the
  remote server (a leak whenever a body comes from user input). Bodies are now sent as text.
- **`file://`, `gopher://`, `dict://`, `ftp://` ... were accepted.** `get("file:///etc/passwd")`
  returned the file. Only `http://` and `https://` are allowed now (checked twice: in Kosh's
  validator and by curl's `--proto`).
- **A URL starting with `-` was parsed as a curl option** (`-o/tmp/x ...`), and URL globbing
  (`[1-100]`, `{a,b}`) could turn one call into many. Nothing is on curl's command line any more
  (the URL, headers and body go in over its stdin as a config file), and globbing is off.
- **API keys were visible in `ps`.** `curl ... -H 'Authorization: Bearer sk-...'` was on the command
  line of a `sh -c` for the whole duration of the request. curl is now started directly (no shell,
  `~/.curlrc` ignored) with only `-q --config -` on its command line.
- **A server could forge the status.** The status was read from a fixed marker (`__WB_STATUS__`) with
  `strstr`, so a response body containing it turned a 500 into a 200 and truncated the body. The status
  now comes from the LAST marker of a per-request random value, and a curl failure is a failure: with
  `--max-filesize` or a dropped connection curl still prints "200", which used to come back as a
  successful, silently truncated response.
- **No timeouts.** A server that never answered hung the program for ever (`openai_set_timeout` stored a
  number that nothing read). Defaults are now 60 s per request (10 s to connect) and 32 MB per response,
  configurable with `http_configure()`; the response cap is enforced even for chunked streams.
- **Header injection.** CR/LF in a header (`session_set_header`, header maps, header blocks) added headers
  of the caller's choosing; a method string could smuggle a request line. Headers and methods are validated
  and a refused request sends nothing. Long header values (JWTs) were silently cut at 1024 bytes in one
  wrapper and at 64 headers in another; both limits are gone.
- **`session_get(s, "@evil.example/x")` changed the host** (`http://api.example.com` + path) and sent the
  session's `Authorization` header there. A session path must start with `/` and not `//`.
- `build_query` / `encode_form` did not URL-encode (`{"q": "a&admin=true"}` added a parameter). They do now.

### openai 2.1.0
- The timeout is enforced; retries are capped at 10 attempts with a backoff cap (it was `sleep(300 * 2^n)`
  with no upper bound) and a total time budget; only 429 / 5xx are retried (a timed-out POST may already
  have been billed, so it is not repeated).
- **The API key is no longer in the client map**: `print client`, `json_encode(client)` and log lines show
  only `sk-****1234`. The key, organization and `base_url` are validated when set (CR/LF would inject
  headers); `base_url` must be https (http only for localhost); a bad one makes the client send nothing.

### dns 1.1.0
- Domain names are validated and URL-encoded (`"example.com&type=TXT"` added a parameter), record types
  are whitelisted, the resolver must be https, and `dns_lookup` returns the first **A** record (it used to
  return the first answer of any type, so a CNAME came back as if it were an IP address).

### Added
- `http_configure(options)`, `url_encode(text)`, `url_decode(text, plus_is_space)`; `requests_configure`,
  `is_https_or_local(url)`; `res["error"]` on every failed request; `dns_query(domain, type)`,
  `dns_set_resolver(url)`. Windows: the WinHTTP path now parses the URL properly (it ignored the port),
  has timeouts and the size cap, and never follows redirects (compile-checked only).

### Breaking
- Anything that relied on `file://`, other schemes, `-d @file` bodies, shell-style URLs, unlimited waits,
  or reading the API key back from `client["api_key"]`. Requests longer than 60 s need
  `http_configure({"timeout_seconds": ...})` (or `openai_set_timeout`).
- `get_retry` / `post_retry` retry only no-response / 408 / 429 / 5xx (not 4xx), at most 10 attempts, with backoff.
- The webi `http_get_h` family shares the new core: a header block with an invalid line is refused.

### Tests
- `tests/security/test_packages.py` grew to 115 HTTP checks against local servers, plus
  `tests/test_requests.kh` (98), `tests/test_openai.kh` (69) and `tests/test_dns_doh.kh` (56); all run in CI.
  The suite was also run under ASan/UBSan and against 12 deliberately broken builds of the C core.
  Against the old code the new tests fail at `file://`, `gopher://`, `-o`, all five `@file` paths, the
  forged status, CR/LF headers and request-line smuggling (and then hang, since the old client has no timeout).

### Versions
`requests` 1.2.0, `openai` 2.1.0, `dns` 1.1.0.

### Still open
`fs` (sandbox), `csv_io`, `dotenv`, `json_db`, `orm`, `logger`, `sqlite`, `swagger`, `tensor` reshape overflow,
`quant` parameter checks (phases B/C), and the Windows WinHTTP path needs a real test run.

## v0.018.0 - 2026-11-18

Package security, phase A1 (from the community review of the non-webi packages). Each problem
below was reproduced first (many on a live process), then fixed, then covered by a test that fails
on the old code. **Several of these change behaviour on purpose**; see *Breaking*.

### Security
- **Six packages never did anything, and said they had.** `ftp`, `ssh_client`, `smtp`, `grpc`,
  `mqtt` and `webi_socket` printed a line and returned success (`ftp_upload()` returned `true`
  without uploading, `send_email()` returned `true` without sending, `ssh_exec()` returned
  `"SSH Output Placeholder"`), so a program could believe an email had gone out or a file had been
  uploaded. They are now marked **experimental** and every call reports failure (`false`, `nil`,
  or gRPC status `UNIMPLEMENTED`) with a `NOT IMPLEMENTED` message; each has `xxx_is_implemented()`.
  `send_email()` also no longer prints the recipient, subject and body. Their tests used to assert
  that the fake success was correct; they now assert the opposite.
- **`uuid` used a predictable generator.** IDs came from `random()`, seeded with the clock in whole
  seconds: 40 programs started in the same second produced the *same* "random" UUID (1 distinct
  id out of 40, measured). Every digit now comes from the system CSPRNG (`secure_token`), with no
  fallback to the weak generator. `uuid_is_valid()` accepted `"zzzzzzzz-zzzz-zzzz-zzzz-zzzzzzzzzzzz"`;
  it now checks hex digits, the version and the variant, and `uuid_is_v4()` is new.
- **`webi_auth` rewritten (2.0.0).** Tokens were `token_<id>_<cpu clock>` (guessable) and `mw_auth`
  accepted *any* non-empty `Authorization` header. Tokens are now `kt1~user~expires~nonce~mac`,
  HMAC-SHA256 signed with your secret (32+ characters, from the environment), expire, carry a
  CSPRNG nonce, and are compared in constant time. `mw_auth` verifies them, rejects with a plain 401
  that does not say why, and with no secret configured rejects **everything** (fails closed).
  Also: secret rotation (`previous_secrets`), `webi_auth_public()` for the login route, case-insensitive
  `Bearer`, `auth_user(req)`. See `docs/webi-auth.md` for what it deliberately does not do
  (stateless tokens cannot be revoked; use short lifetimes and HTTPS).

### Added
- **Package status in `kh`.** `package.json` may say `"status": "experimental"` plus a
  `"status_note"`. `kh install` warns (also for a dependency); `kh search`, `kh list`, `kh show` and
  `kh info` mark it. `tools/gen_registry.py` copies the status into the registry and refuses an
  experimental package without a note or whose registry description does not start with
  `EXPERIMENTAL`. The README and `docs/packages.md` list experimental packages separately.
- `tests/security/test_packages.py`: process-level checks (simultaneous uuids; `webi_auth` on a real
  server: login, expiry, tampering, forged admin token, env secret, fails closed). The package tests
  for uuid, webi_auth and the six placeholders now run in CI (webi_auth's and the placeholders'
  tests were not run by CI before).

### Breaking
- `auth_create_token(user_id)` is gone: it needs `(user_id, secret, ttl_seconds)`. Tokens issued by 1.x
  are not valid. `mw_auth` needs `webi_auth_configure` / `webi_auth_secret_from_env`.
- `ftp_upload`, `ftp_download`, `mqtt_publish`, `mqtt_subscribe`, `send_email`, `ws_send`, `ws_broadcast`
  now return `false`; `ssh_exec` returns `nil`; `grpc_call` returns status `UNIMPLEMENTED`.
  Code that "worked" against the placeholders was not doing anything.
- `uuid_is_valid()` is stricter. `smtp` no longer depends on `requests`.

### Versions
`webi_auth` 2.0.0, `uuid` 1.1.0, `ftp` `grpc` `mqtt` `smtp` `ssh_client` `webi_socket` 1.0.1.

### Not yet done (phase A2 and later)
`requests`/`openai` hardening (found while reviewing, not fixed here): `file://` and other schemes
are accepted, a URL starting with `-` is parsed as a curl option, a malicious server can forge the
reported status, API keys are visible in `ps`, there is no request timeout (the `openai` timeout
setting is stored but never used), `build_query` does not URL-encode, and header values containing
CR/LF can inject headers. Then `fs`, `csv_io`, `dotenv`, `json_db`, `orm`, `logger`, `sqlite`,
`swagger`, `dns` (see the review notes in the project discussion).

## v0.017.0 - 2026-11-15

**Breaking change in webi 1.4.0: `render()` now HTML-escapes `{{key}}`.** This closes the
biggest remaining item of the community security review (cross-site scripting through templates)
and is the "auto-escaping by default" item of `docs/phase5-hardening-and-design-plan.md`. It gets
its own version because it can change what an existing app outputs.

### Changed (breaking)
- **`{{key}}` is escaped** (`&` `<` `>` `"` `'`), in `render()` and `render_file()`. Verified on a
  running server before the change: a request value `<script>alert(1)</script>` came out of
  `render()` verbatim.
- **`{{{key}}}` (three braces) inserts a value as-is**, for HTML you built yourself.
  `render_raw()` / `render_file_raw()` keep the old unescaped behaviour for a whole template
  (also available while migrating).
- **How to upgrade:** a placeholder that carries plain text needs no change (and is now correct:
  an `&` in a name used to produce broken markup). A placeholder that carries HTML you built:
  change `{{x}}` to `{{{x}}}`. Don't pass an already-escaped value to `{{x}}` (it would be
  escaped twice).

### Fixed
- **A value could read other template variables.** The old `render()` replaced one key after
  another over the whole string, so a user-supplied value containing `{{other}}` was expanded by a
  later key (order dependent). Rendering is now a single left-to-right pass; inserted values are
  never scanned again.
- `render()` was written in Kosh and called `str_replace` once per variable (see
  `docs/webi-performance-analysis.md`). It is now native C, linear in the template size, and
  rejects non-string templates / non-map variables with a clear error.

### Notes
- Escaping covers text and quoted attribute values. It does not make `<script>`/`<style>`
  content, unquoted or event-handler attributes, or URLs (`href="{{url}}"` with `javascript:`)
  safe; this is spelled out in `docs/webi.md`.
- Still open: the old per-request header parsing in `webi_handle` (duplicate headers,
  percent-decoding of query/form values).

### Tests
- `tests/test_webi_template.kh` (41 checks; 16 fail on the old `render()`), plus 4 checks on the
  wire in `tests/webi_http/test_http_hardening.py` (117 in total).

## v0.016.3 - 2026-11-15

webi production hardening (phase 2 of the community review). As before, each problem was
reproduced on a running server first, then fixed, then locked in with a test that fails on the
old behaviour. **Nothing here changes an app that does not opt in**, except the three fixes
marked *(behaviour change)*.

### Added
- **`webi_production(app, opts)`**: debug off (and `webi_debug(app, true)` refused), security
  headers on every response, a cookie policy, and CORS closed by default, in one call.
- **`webi_security_headers(app, opts)`**: `X-Content-Type-Options`, `X-Frame-Options`,
  `Referrer-Policy`, optional `Content-Security-Policy` (or report-only), `Permissions-Policy`,
  and `Strict-Transport-Security` (sent only for requests a TLS proxy marks as https). Applies to
  404s, middleware rejections and static files too; a header the handler set is never overwritten.
- **`webi_cookie_policy(app, opts)`**: adds `Secure`, `HttpOnly` and `SameSite` to any cookie that
  lacks them, with a `js_readable` list of cookie names that must not get `HttpOnly`.
- **`webi_limits(app, opts)`**: `max_header_bytes`, `max_body_bytes`, `read_timeout_seconds` and
  `request_timeout_seconds` are now configurable. Out-of-range or mistyped values stop the server
  from starting with a message instead of being ignored.
- **Whole-request timeout** (default 60 s). Before, only each single `recv` had a 30 s timeout, so
  a client sending a byte every 29 s could hold the single-threaded server for ever. The deadline
  is checked before every read, and also bounds how long the server waits on a client that
  stops reading its response (`SO_SNDTIMEO`).
- **`webi_api_keys_from_env(app, "VAR")`** loads API keys from an environment variable instead
  of source code; unset/empty fails closed. New native **`env_var(name, default)`**.
- Unknown options to any of these functions are reported (typo protection).

### Fixed
- **`webi_run_host(app, "127.0.0.1", port)` did not bind 127.0.0.1.** The host was ignored and the
  server always listened on every interface, so a "local-only" dev server was reachable from the
  network. The host is now honoured (IPv4 address, `localhost`, or `0.0.0.0`); an invalid host
  stops the server with a message. `webi_run()` still listens on every interface. *(behaviour change)*
- **`header_get()` was case-sensitive.** HTTP header names are case-insensitive, and proxies and
  HTTP/2 send them lower-cased, so `x-api-key`, `origin`, `cookie` and `x-csrf-token` could be
  missed: API-key auth rejected valid clients, and CORS/CSRF checks looked at the wrong thing.
  Lookup is now case-insensitive everywhere. *(behaviour change)*
- The CSRF token comparison used `==`; it is now constant-time (API keys already were).
- A request body is allocated as it arrives instead of `Content-Length` bytes up front, so a client
  claiming a huge body costs memory only for what it sends.
- `mw_cors` without `webi_set_cors_origins()` now prints a one-time warning that it allows every
  origin; in production mode the default is no cross-origin access. *(behaviour change in production mode only)*
- Debug mode combined with listening on every interface now prints a warning.

### Tests
- `tests/test_webi_production.kh` (67 checks) and 31 more socket-level checks in
  `tests/webi_http/test_http_hardening.py` (113 in total): limits, idle/trickle/slow-body timeouts,
  security headers and cookie flags on the wire, host binding, invalid configuration. Mutation
  checks caught every deliberately broken build; a weak timeout test found that way was rewritten.

### Notes
- webi is now `1.3.0`; `kh update webi` picks it up.
- Still not changed (next release, because it can change existing output): `render()` auto-escaping
  and its `{{value}}` re-substitution, and the old per-request header parsing in `webi_handle`
  (duplicate headers, percent-decoding of query/form values).

## v0.016.2 - 2026-11-13

webi HTTP-layer hardening (phase 1 of the review by a community reviewer). Every issue below
was first reproduced against a running server, then fixed, then locked in with a test that
fails on the old code.

### Security
- **Response-header injection.** A CR/LF in a value passed to `res_with_header()`,
  `res_with_cookie()` or `res_with_secure_cookie()` (for example a field from a JSON body)
  could add headers such as `Set-Cookie`. Those helpers now refuse such values, and the native
  server drops any header, cookie or Content-Type containing a control character, so a response
  map built by hand cannot bypass it. A cookie name/value/path with `;` is refused too, and
  `same_site` is validated. Handlers can no longer override `Content-Length`,
  `Transfer-Encoding` or `Connection`.
- **Strict request parsing** (new `wb_read_request_strict`, one shared reader for the POSIX and
  Windows servers). Refused with `400/413/414/431/501`: duplicate or non-numeric
  `Content-Length`, `Transfer-Encoding` (with `Content-Length` = 400, alone = 501), folded
  headers, header names that are not tokens, NUL/control characters/bare CR or LF, malformed or
  over-long request lines, more than 100 header lines, a body shorter than `Content-Length`,
  and NUL bytes in a body. Header names are matched exactly and case-insensitively:
  `CONTENT-LENGTH` now works, `X-Content-Length` is no longer mistaken for it.
- A client that disconnected in the middle of a response could kill the whole server
  (`SIGPIPE`). Sends now retry partial writes and never raise `SIGPIPE`.

### Fixed
- **Binary files were truncated.** `serve_static()` read files into a C string, so a PNG/JPG/PDF
  was cut at its first NUL byte (a 650-byte file was sent as 4 bytes). The native server now
  streams static files byte for byte from disk (up to 64 MB). Text types still fill `body`.
- **Long headers and cookies broke the response.** Headers were written through a 256-byte
  buffer, which cut off the line terminator of anything longer (a typical JWT cookie), merged
  the body into the headers and sent an empty body. Headers of any length are now written in full.
- A request body containing a NUL byte made the server wait for the 30 s timeout and answer
  with nothing; it is now an immediate `400`.
- Status `429` (and 408, 413, 414, 431, 501, ...) now carry their proper reason phrase instead of "OK".
- **Compiler:** `import "name"` crashed (a multi-exabyte `malloc`) when a *folder* called `name`
  sat next to the importing file, because folders were opened as if they were modules. Folders
  are now skipped, and the real package is found.

### Tests
- `tests/webi_http/test_http_hardening.py`: 82 checks against a real server over raw sockets,
  also run under ASan/UBSan with halt-on-error; checked against deliberately broken builds.
- `tests/fixtures/import_dir_shadow/check.kh` for the compiler fix. Both run in CI (Linux/macOS).

### Notes
- webi is now `1.2.1`. `kh update webi` picks it up.
- Not changed here, on purpose (next release, because it can change existing apps' output):
  `render()` auto-escaping, CORS and cookie defaults, security-headers middleware.

## v0.016.1 - 2026-11-13

### Added
- **`kh` can now inspect what is installed**, like `pip`:
  `kh list` (installed packages and versions, offline), `kh list --outdated` / `kh outdated`,
  `kh show <name>` (files, requires, required-by), `kh update <name>` / `kh update --all`
  (verified, atomic, never downgrades), `kh check [name]` (missing files, files modified since
  install, missing dependencies; exit code 1 on problems), `kh freeze` (`name==version`),
  `kh search [term]`, and `kh uninstall` as an alias of `kh remove`.
- `kh install` records the file list, dependencies and verified SHA-256 of each file in the
  package's local `package.json` so the commands above work offline. Older installs still work
  (they just have no checksums for `kh check` to re-verify).
- 43 more checks in `tests/kh/test_kh_install.py` (119 in total), checked against deliberately
  broken builds and run under ASan/UBSan with leak checking.

### Changed
- **`kh list` now shows installed packages** (it used to list the registry). Browsing the
  registry moved to `kh search`. `kh installed` still works as an alias of `kh list`.
- `kh info` also says whether the package is installed, and whether an update is available.

### Fixed
- `kh remove` left every file except the main one and `package.json` behind for multi-file
  packages (`webi`, `vision`, `openai`, ...), so the package folder could never be deleted.
  It now removes the whole folder and warns if another installed package depends on it.
- `kh search` no longer cuts a UTF-8 character in half when it shortens a description.
- Added `.gitattributes` (`*.bat` as CRLF, `*.sh` as LF) so Windows checkouts stop showing
  `build.bat` as modified. Removed the stray `src/interpreter.h.bak`.

## v0.016.0 - 2026-10-27

### Security fixes
- **`kh install` now verifies every file** against a per-file SHA-256 published in the
  registry, downloads into a staging directory first, and installs nothing (leaving an
  existing install untouched) if any download, checksum or file name is bad. Missing or
  malformed checksums are refused (`--no-verify` overrides, with a warning). Previously a
  failed download of an extra file still reported success and left a half-installed package.
- **Heap buffer overflow** in the curl command builder used by `requests`
  (`http_request`) and webi on POSIX: every `'` in a URL or header expands to
  four bytes but only two were reserved. Found with AddressSanitizer;
  regression test `tests/regression_curl_quote_overflow.kh`.
- **`kh` package manager hardening:** package names, registry-supplied URLs
  and registry-supplied file names are validated before they reach a shell
  command or a filesystem path (no shell metacharacters, no `..`); truncated
  commands are refused.
- **Rate limiter** (`rate_limit_check`) could fail open: expired entries were
  never reused, so 1024 distinct keys over a server's lifetime disabled it
  permanently, and a full table allowed everything. Expired entries are now
  reused and, under a flood of live keys, low-count entries are evicted so
  keys already over the limit stay blocked. Regression test
  `tests/test_rate_limit.kh`.
- `crypto_lib.c` was never linked, so `sha256`, `password_hash` and
  `password_verify` did not exist at runtime. It is now built and registered;
  password salts come from the OS CSPRNG instead of `rand()`; the stored
  PBKDF2 iteration count is range-checked; webi's API-key comparison is
  constant-time.

### Added
- `kh` dependency installation: a package's `"dependencies"` are installed first
  (cycle-safe, depth-limited). Eight packages (`dns`, `nn`, `openai`, `orm`, `smtp`,
  `swagger`, `webi_auth`, `webi_socket`) imported another package that `kh install` never
  fetched, so they failed to import after a normal install.
- `kh sha256 <file>`, and `KH_REGISTRY_URL` / `KH_RAW_BASE` (https:// or file:// only) for
  mirrors and offline tests.
- `tools/gen_registry.py`: generates the registry's versions, file lists, dependencies and
  checksums from each package's `package.json` (CI fails on drift).
- `tests/kh/test_kh_install.py` (76 checks): tampering, truncation, missing/malformed
  checksums, atomic upgrades, dependencies, and that `webi`, `vision`, `openai`, `nn` import
  after a plain install.
- Native crypto builtins: `hmac_sha256`, `constant_time_equals`,
  `hkdf_sha256`, `x25519_public`, `x25519_shared`,
  `chacha20poly1305_encrypt`, `chacha20poly1305_decrypt` (RFC 8439 / 7748 /
  5869, no external library) and DNS helpers `dns_reverse`,
  `dns_resolves_to`.
- **webi 1.2.0 - encrypted channel** (opt-in, runs on top of TLS; read
  `docs/webi-threat-model.md` first): X25519 handshake, HKDF key schedule,
  ChaCha20-Poly1305 packets with counter nonces and a replay window
  (`secure.kh`, `secure_http.kh`); `require_secure` with a `public` path list;
  `bot_paths` served in the clear only to crawlers verified by
  forward-confirmed reverse DNS (`bot.kh`); a JavaScript client served from
  `/_webi/client.js` plus a `bootstrap` shell page for browsers
  (`client/webi.js`); an optional live self-check at `/_webi/proof`.
- `nn` and `quant` packages added to the registry.
- Tests: crypto, AEAD/X25519/HKDF (RFC and OpenSSL vectors), channel, HTTP
  integration, crawler verification, DNS, rate limiter, client serving, JS
  client (vectors, end-to-end against a real server, jsdom), and two
  deterministic fuzzers (`tests/fuzz/fuzz_webi.kh`,
  `tests/js/fuzz_webi_js.js`). See `docs/webi-testing.md`.
- CI: Linux added alongside Windows, an AddressSanitizer/UBSan run, and the
  new suites.
- `make OCR=1` builds the Tesseract OCR bridge (`src/ocr_lib.c`) and registers the
  `ocr_*` natives. It was not wired into the build at all before, so `import "ocr"`
  loaded but every call failed with `Undefined variable 'ocr_init'`. CI builds it and
  runs `tests/test_ocr.kh`.
- OCR test fixtures (`examples/ocr_test.png`, `ocr_paragraph.png`,
  `ocr_paragraph_rot90cw.png`, `ocr_french.png`), generated synthetic text; they were
  referenced by the test but never committed.
- `SECURITY.md`, `CONTRIBUTING.md`, and `tools/gen_readme_packages.py` (regenerates the
  package tables from `packages/registry.json`; CI fails on drift).

### Changed
- Registry repaired: `kh install webi` omitted the four new secure-channel files and
  `kh install vision` / `openai` omitted 11 and 9 sibling files, so those installs were
  incomplete; `tensor` was listed as 1.0.0 although the package is 2.0.0.
- 14 package manifests were saved as UTF-16 (a PowerShell `>` redirect artifact) and are
  now UTF-8; their `author` no longer names the suspended GitHub account.
- Rebrand finished: every remaining "Khan" is now "Kosh" (the author's name
  and personal links are unchanged); the playground WASM was patched in place
  (same-length rename) and should be rebuilt with `playground/build.sh`.
- `webi_version()` and the server `Server:` header report `webi/1.2.0`.
- Removed dead files (`src/khan.c`, `src/interpreter.h.bak`, duplicate
  `portfolio/` and `docs/RESULTS.md`).
- `tests/test_vision.kh` now uses a generated fixture
  (`tests/fixtures/sample.png`); it previously failed because
  `examples/photo.png` was never committed.
- README redesigned and shortened; the reference material moved to `docs/`
  (`install`, `packages`, `language`, `stdlib`, `architecture`, `status`, `roadmap`,
  `project-structure`). Corrected stale claims (package count, OCR being a required
  dependency, CI covering macOS).
- `docs/ocr.md` now describes OCR as an opt-in build.
- `Projects/portfolio` links to the current GitHub account.
- Removed an accidentally committed test artifact (`app.db`) and ignore `*.db`.

### Known limitations
- **No independent cryptographic or protocol review** of the channel; do not
  describe it as "100% secure". Fuzzing and the test suites find
  implementation bugs, not design flaws.
- The channel assumes TLS (the handshake is not authenticated on its own).
- Not yet exercised in real browsers (Chrome, Firefox, Safari) or on Windows.
- The JS client is not constant-time; script running in the page can read the
  session key. Text bodies only. Counters and sessions live in process memory.
- `kh install` verifies checksums, but the registry and the packages live in the same repository, so a compromised repository is not covered (that needs a signed registry).

## v0.015.0

Fresh-start release (new repository).
