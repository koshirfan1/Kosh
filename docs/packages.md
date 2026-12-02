# Packages and the `kh` package manager

[← Back to the README](../README.md)

## Package Manager — kh

Kosh ships with `kh.exe` — a package manager that downloads packages from the official registry hosted on GitHub.

### Commands

| Command | Description |
|---|---|
| `kh install <n>` | Download and install a package and its dependencies, verifying every file against the registry's SHA-256 |
| `kh install <n> --no-verify` | Install without the checksum check (a registry you trust only) |
| `kh list` | Show the packages installed on this computer, with versions (like `pip list`; works offline) |
| `kh list --outdated` / `kh outdated` | Only the installed packages that have a newer version in the registry |
| `kh show <n>` | Details of an installed package: version, location, files, what it requires, what requires it |
| `kh update <n>` / `kh update --all` | Reinstall (verified, atomic) packages whose registry version is newer; never downgrades |
| `kh check [n]` | Offline health check: missing files, files changed since install, missing dependencies. Exit code 1 if anything is wrong |
| `kh freeze` | Print installed packages as `name==version`, one per line |
| `kh search [term]` | Browse the registry, or search names and descriptions (this is what `kh list` used to do) |
| `kh info <n>` | Show a package's registry entry (and whether you have it installed) |
| `kh remove <n>` / `kh uninstall <n>` | Remove an installed package and all its files; warns if another installed package needs it |
| `kh sha256 <file>` | Print a file's SHA-256 |
| `kh installed` | Same as `kh list` (kept for older scripts) |

### How it works

- Packages are installed to `C:\Users\<you>\.kosh\packages\<name>\` on Windows, or `~/.kosh/packages/<name>/` on Linux/macOS
- The registry lives at `packages/registry.json` in this repo
- `import "<name>"` in any `.kh` file automatically resolves installed packages

```bash
kh install math
```
```kosh
import "math"
print math_sqrt(144)    # 12
print PI                # 3.14159...
```

### Package status: stable or experimental

A package whose `package.json` says `"status": "experimental"` (with a `"status_note"`) is not ready for production use. Today that means the three placeholders that have **no real implementation**: `grpc`, `mqtt` and `webi_socket` (they need raw TLS sockets or HTTP/2, which Kosh does not have yet). `ftp`, `smtp` and `ssh_client` were placeholders until v0.022.0 and are now real (they run `curl` / the system `ssh`; see their file headers for the security defaults). The placeholders used to print a line and return success, so a program could believe an email had been sent or a file uploaded when nothing had happened. Since 1.0.1 every call reports failure (`false`, `nil`, or gRPC status `UNIMPLEMENTED`) and prints a `NOT IMPLEMENTED` message, and each package has an `xxx_is_implemented()` function that returns `false`.

`kh` makes the status hard to miss: `kh install` prints a warning (also when the package is only a dependency), and `kh search`, `kh list`, `kh show` and `kh info` mark it `[experimental]` / `EXPERIMENTAL`. It still installs, because the point is to tell you, not to block you. For authors: `tools/gen_registry.py` copies the status into the registry and refuses an experimental package without a note, or whose registry description does not start with `EXPERIMENTAL`.

### Integrity and dependencies

`kh install` does not trust a download just because it arrived:

1. Every file is downloaded into a staging directory first.
2. Each file's SHA-256 is compared with the one the registry lists for it (`"sha256": {"math.kh": "..."}`). A missing, malformed or non-matching checksum **aborts the install**: nothing is installed, and an existing install of the package is left exactly as it was.
3. Only after every file verified are they moved into place.
4. Packages listed under `"dependencies"` (for example `openai` needs `requests`) are installed first, the same way. A dependency that is already installed is not fetched again; a cycle or a chain deeper than 8 is refused.

What this protects against: corrupted or truncated downloads, a stale CDN cache serving a mix of old and new files, and a file that changed without the registry being updated. What it does **not** protect against: someone who can change both a package file *and* the registry that lists its checksum, because they live in the same repository. Defending against that needs a signed registry. Signing is implemented (Ed25519, see [SIGNING.md](SIGNING.md)) but stays **off until the maintainer configures a key**: until then `kh` prints `registry signature NOT checked` and only the SHA-256 checks apply.

`--no-verify` skips step 2 and prints a warning. Use it only for a registry you trust.

At install time `kh` also records the package's file list, dependencies and verified checksums in its local `package.json`. `kh show` reads them, and `kh check` uses the checksums to notice a file that was edited or corrupted afterwards. A package installed by an older `kh` (or with `--no-verify`) has no checksums recorded, so `kh check` can only look for missing files and dependencies there; reinstall it to record them.

Environment variables (for mirrors and tests; only `https://` and `file://` are accepted, never plain `http://`): `KH_REGISTRY_URL` (the registry JSON) and `KH_RAW_BASE` (the folder holding the package files).

Package authors: the registry's versions, file lists, dependencies and checksums are generated from each package's `package.json` by `python3 tools/gen_registry.py`. Run it after changing any shipped file and commit the result; CI fails if you forget. `kh remove` warns, but does not stop you, if another installed package depends on the one you remove.

## Packages

Every package installs the same way, regardless of category: `kh install <name>`, then `import "<name>"`.

<!-- PACKAGES-TABLE:BEGIN -->
38 packages in 7 categories.

### Core & CLI

| Package | Version | Description |
|---|---|---|
| `math` | 2.1.0 | Advanced math functions: sqrt, pow, gcd, primes, factorial, mean |
| `strings` | 1.1.0 | String utilities: split, trim, replace, pad, repeat, contains, join |
| `collections` | 1.1.0 | Functional array helpers: sort, filter, map_each, reduce, find, unique, chunk, zip, sort_by |
| `colors` | 1.0.0 | Terminal color output using ANSI codes: red, green, bold, boxes, etc. |
| `argparse` | 1.1.0 | Command-line argument parser |
| `validation` | 1.1.0 | Data validation utilities: emails, lengths, numeric checks |
| `dotenv` | 1.1.0 | Load environment variables from .env files |
| `uuid` | 1.1.0 | Unique ID generation: uuid_v4 (CSPRNG), short IDs, named entity IDs, sequential counters, strict validation |
| `events` | 1.1.0 | Event emitter system: on, emit, once, off, history — built for Kosh Engine game events |
| `logger` | 1.1.0 | Structured logger: debug/info/warn/error levels, file output, silent mode |
| `test` | 1.1.0 | Unit testing framework: assertions, test suites, pass/fail reporting |
| `datetime` | 1.1.0 | Date and time utilities: timer, elapsed, human-readable duration, sleep helpers |

### Web: the webi ecosystem

| Package | Version | Description |
|---|---|---|
| [`webi`](webi.md) | 1.4.0 | Lightweight web framework: routing, requests, responses, middleware, HTTP server |
| `webi_auth` | 2.0.0 | Signed, expiring bearer tokens (HMAC-SHA256) and fail-closed auth middleware for the Webi framework |
| `webi_socket` ⚠️ | 1.0.1 | EXPERIMENTAL (not implemented): WebSocket placeholder for Webi. ws_route() is a plain GET route; ws_send/ws_broadcast return false. |
| `morgos` | 1.1.0 | Morgan-style HTTP request logger for webi: colored status, elapsed time, response size — as a swappable after-hook |

### HTTP, APIs & testing

| Package | Version | Description |
|---|---|---|
| `requests` | 1.2.0 | HTTP client v1.2: http/https only, timeouts, size caps, URL-encoded queries, sessions, capped retries |
| `postman` | 1.0.0 | API testing toolkit: send requests, assert responses, run test suites |
| `swagger` | 1.1.0 | Swagger UI and API documentation generator |
| `openai` | 2.1.0 | OpenAI API client: chat completions, conversations, embeddings, moderation, model listing. Enforced timeouts, capped retries, API key kept out of the client map, https-only base URL. |

### Data & storage

| Package | Version | Description |
|---|---|---|
| `fs` | 1.2.0 | File system utilities: read, write, append, copy, path helpers, JSON config |
| `csv_io` | 1.2.0 | CSV file reader and writer |
| `json_db` | 1.2.0 | Simple NoSQL database using JSON files |
| `orm` | 1.2.0 | Simple Object-Relational Mapper for JSON databases |
| `sqlite` | 1.2.0 | SQL Database bridge for high-speed local data persistence *(needs libsqlite3 (dev headers) to build)* |

### Computer vision & OCR

| Package | Version | Description |
|---|---|---|
| `vision` | 3.0.0 | Full classical computer-vision toolkit: image I/O, filters (blur/sharpen/emboss/edges), thresholding (fixed/Otsu/adaptive), morphology, connected-component blob detection, histograms, drawing, template matching, HSV color-range detection, and real Haar-cascade face detection (Viola-Jones). All native/fast, no ML framework required. |
| [`ocr`](ocr.md) | 1.1.0 | Real OCR via Tesseract: text, word-level boxes, orientation correction, searchable PDF, char whitelist, multi-language *(opt-in: build with `make OCR=1` (needs libtesseract))* |

### AI / ML utilities

| Package | Version | Description |
|---|---|---|
| [`tensor`](tensor.md) | 2.0.0 | Native n-dimensional tensors with automatic differentiation |
| [`nn`](nn.md) | 1.1.0 | Minimal neural-network module on top of tensor: Dense, ReLU, Sequential, MSE/cross-entropy losses, SGD and Adam optimizers. Requires the tensor package. |
| `kbrain` | 1.1.0 | Simple machine learning and AI utilities |
| `nlp` | 1.1.0 | Natural Language Processing and Sentiment Analysis |
| `quant` | 1.1.0 | Accuracy-preserving quantization in pure Kosh: per-channel calibration, bias correction, outlier-aware sparse decomposition and mixed-precision strategies. |

### Networking & protocols

| Package | Version | Description |
|---|---|---|
| `dns` | 1.1.0 | DNS lookups over DNS-over-HTTPS: validated names, URL-encoded queries, typed answers, https-only resolver |
| `ftp` | 2.0.0 | FTP / FTPS / SFTP client (curl): TLS required by default, certificates verified, no secrets on the command line, atomic downloads. |
| `grpc` ⚠️ | 1.0.1 | EXPERIMENTAL (not implemented): gRPC client placeholder. Every call returns status UNIMPLEMENTED; no call is made. |
| `mqtt` ⚠️ | 1.0.1 | EXPERIMENTAL (not implemented): MQTT client placeholder. Publish/subscribe report failure; nothing is sent. |
| `smtp` | 2.0.0 | SMTP client (curl): STARTTLS/TLS required by default, certificates verified, header injection refused, UTF-8 safe base64 body. |
| `ssh_client` | 2.0.0 | SSH client (system OpenSSH): key authentication only, host keys always verified, no local shell, quoted arguments. |
<!-- PACKAGES-TABLE:END -->

Full detail on the packages below is in their own docs where noted; everything else is documented inline in its `.kh` source under `packages/<name>/`.

## Examples for a few core packages

### math

```kosh
import "math"

print math_sqrt(144)        # 12
print math_pow(2, 10)       # 1024
print math_factorial(6)     # 720
print math_gcd(48, 18)      # 6
print math_is_prime(97)     # true
print math_mean([1,2,3,4])  # 2.5
print PI                    # 3.14159265...
print E                     # 2.71828182...
```

### strings

```kosh
import "strings"

print str_trim("  hello  ")               # hello
print str_replace("foo bar foo", "foo", "baz")  # baz bar baz
print str_split("a,b,c", ",")            # ["a", "b", "c"]
print str_join(["x", "y", "z"], " | ")   # x | y | z
print str_starts_with("hello", "hel")    # true
print str_reverse("Kosh")                # hsoK
print str_pad_left("5", 3, "0")          # 005
```

### colors

```kosh
import "colors"

print red("error occurred")
print green("build passed")
print yellow("warning: low memory")
print bold("important message")
print_success("Tests passed")
print_error("File not found")
print_warn("Deprecated API")
print_info("Server started on port 8080")
```

### requests

```kosh
import "requests"

let res = get("https://api.example.com/users")
if ok(res):
    let users = json(res)
    print users[0]["name"]
else:
    raise_for_status(res)

# POST JSON
let data = {"name": "Irfan", "lang": "Kosh"}
let res2 = post_json("https://api.example.com/users", data)
print status(res2)
```

### postman

```kosh
import "postman"

let pm = pm_new_with_base("https://jsonplaceholder.typicode.com")

pm = pm_get(pm,      "GET todo",   "/todos/1")
pm = pm_post_json(pm, "POST todo", "/todos", {"title": "Learn Kosh", "completed": false})
pm = pm_assert(pm,   "math works",  1 + 1 == 2)

let fake = {"status": 200, "body": "{\"id\": 1}", "success": true}
pm = pm_expect_status(pm,     "status 200",  fake, 200)
pm = pm_expect_json_field(pm, "id equals 1", fake, "id", 1)

pm_run(pm)
```

Output:
```
  Kosh Postman ─ Test Results
  ══════════════════════════════════════

  PASS  GET todo  [200]
  PASS  POST todo  [201]
  PASS  math works  [0]
  PASS  status 200  [200]
  PASS  id equals 1  [200]

  ══════════════════════════════════════
  Total: 5   Passed: 5   Failed: 0
  ══════════════════════════════════════
  ✓ All 5 tests passed!
```
