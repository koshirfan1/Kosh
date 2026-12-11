# Language extensions (v0.023.0)

## Operators
| Syntax | Meaning |
|---|---|
| `x += e`, `-=`, `*=`, `/=`, `%=` | `x = x <op> e`. Targets: variables, `a[i]`, `m["k"]`, `obj.attr`. The target is evaluated twice, so it must be side-effect free (no calls): `f() += 1` is a syntax error. |
| `a ** b` | Power, right associative, binds tighter than unary minus on its left (`-2 ** 2 == -4`, `2 ** -1 == 0.5`). Desugars to `pow(a, b)`. |

## UTF-8 text (`len`/`substring` still count bytes)
`utf8_len(s)`, `utf8_substring(s, start [, count])`, `chars(s)`, `ord(s)`, `chr(n)`, `utf8_valid(s)`.
Malformed bytes count as one character each, so these never hang or read out of bounds.

## Files and directories
`list_dir(path)` (sorted, `nil` if unreadable), `make_dir(path)` (mkdir -p), `is_dir(path)`,
`file_size(path)`, `copy_file(src, dst)`, `rename_file(from, to)`.

## Binary data
`read_bytes(path [, offset, count])` → array of numbers 0..255 (max 32 MB per call),
`write_bytes(path, array [, append])`.

## Processes
`exec(argv [, opts])` runs a program without a shell: `exec(["ffmpeg", "-i", "a b.mp4", "out.gif"])`.
`opts`: `timeout_s` (default 600, exact), `max_bytes` (stdout cap, 16 MB), `stdin` (string).
Returns `{ok, code, stdout, stderr, error}`; `stderr` keeps its first 2 KB.

## HTTP to a file
`http_download(url, path [, opts])` stores the body byte-for-byte (written to `path.part`, renamed on
success). `opts`: `method`, `headers` (map), `body` (≤ 64 KB), `timeout_s`, `max_bytes`.
Returns `{ok, status, bytes, path, error}`. Follows up to 5 http/https redirects.

## Security notes
* `exec()` runs any program the script names, with the script's own privileges. Never build `argv[0]`
  from untrusted input. There is no shell, so arguments are never re-parsed, but a program such as
  `sh -c` or `ffmpeg` can still do what its arguments say.
* `http_download()` accepts only `http://` and `https://` (redirects too), keeps credentials out of the process
  list (the URL and headers go to curl on stdin) and never leaves a half-written file at the target path.
* `read_bytes()` refuses more than 32 MB per call; `list_dir`, `make_dir`, `copy_file` and `rename_file`
  do not sandbox paths (use the `fs` package's sandbox when paths come from users).
