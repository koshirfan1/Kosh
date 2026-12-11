// ===========================================================================
// NOTE: windows.h's winnt.h defines an enum constant literally named
// "TokenType" (part of _TOKEN_INFORMATION_CLASS, used by the Win32 security
// token APIs). That collides with a type name, not just another constant,
// so no #include ordering can fix it — one of the two names has to change.
// Kosh's own lexer token-kind enum was renamed to TokenKind (see token.h)
// specifically to avoid this clash permanently, regardless of include order.
// ===========================================================================
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <winhttp.h>
#endif

#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "requests_lib.h"

// ---------------------------------------------------------------------------
// Helper: build result map
// ---------------------------------------------------------------------------
static Value make_response(long status, const char *body, int success) {
    Value m = value_map_empty();
    map_set(&m, "status",  value_number((double)status));
    map_set(&m, "body",    value_string(body ? body : ""));
    map_set(&m, "success", value_bool(success));
    return m;
}

// ---------------------------------------------------------------------------
// Helper: check args
// ---------------------------------------------------------------------------
static int req_check(Interpreter *interp, const char *fn,
                     int expected, int actual) {
    if (actual < expected) {
        fprintf(stderr, "Runtime error: %s() expects %d argument(s), got %d\n",
                fn, expected, actual);
        if (interp) interp->had_runtime_error = 1;
        return 0;
    }
    return 1;
}

// ===========================================================================
// Inline JSON encoder (shared by both platforms for http_post_json)
// Kept here to avoid a cross-module dependency on json_lib.c
// ===========================================================================
static void req_buf_append(char **buf, int *len, int *cap, const char *s, int slen) {
    while (*len + slen + 1 > *cap) {
        *cap = *cap ? *cap * 2 : 256;
        *buf = realloc(*buf, *cap);
    }
    memcpy(*buf + *len, s, slen);
    *len += slen;
    (*buf)[*len] = '\0';
}
static void req_buf_char(char **buf, int *len, int *cap, char c) {
    req_buf_append(buf, len, cap, &c, 1);
}
static void req_json_string(const char *s, char **buf, int *len, int *cap) {
    req_buf_char(buf, len, cap, '"');
    for (const char *p = s; *p; p++) {
        if      (*p == '"')  { req_buf_append(buf, len, cap, "\\\"", 2); }
        else if (*p == '\\') { req_buf_append(buf, len, cap, "\\\\", 2); }
        else if (*p == '\n') { req_buf_append(buf, len, cap, "\\n",  2); }
        else if (*p == '\r') { req_buf_append(buf, len, cap, "\\r",  2); }
        else if (*p == '\t') { req_buf_append(buf, len, cap, "\\t",  2); }
        else req_buf_char(buf, len, cap, *p);
    }
    req_buf_char(buf, len, cap, '"');
}
static void req_json_encode(Value v, char **buf, int *len, int *cap) {
    char tmp[64];
    switch (v.type) {
        case VAL_NIL:
            req_buf_append(buf, len, cap, "null", 4); break;
        case VAL_BOOL:
            if (v.as.boolean) req_buf_append(buf, len, cap, "true", 4);
            else              req_buf_append(buf, len, cap, "false", 5);
            break;
        case VAL_NUMBER:
            if (v.as.number == (long long)v.as.number)
                snprintf(tmp, sizeof(tmp), "%lld", (long long)v.as.number);
            else
                snprintf(tmp, sizeof(tmp), "%.17g", v.as.number);
            req_buf_append(buf, len, cap, tmp, (int)strlen(tmp)); break;
        case VAL_STRING:
            req_json_string(v.as.string, buf, len, cap); break;
        case VAL_ARRAY:
            req_buf_char(buf, len, cap, '[');
            for (int i = 0; i < AS_ARRAY_COUNT(v); i++) {
                if (i) req_buf_append(buf, len, cap, ", ", 2);
                req_json_encode(AS_ARRAY_ITEMS(v)[i], buf, len, cap);
            }
            req_buf_char(buf, len, cap, ']'); break;
        case VAL_MAP:
            req_buf_char(buf, len, cap, '{');
            for (int i = 0; i < AS_MAP_COUNT(v); i++) {
                if (i) req_buf_append(buf, len, cap, ", ", 2);
                req_json_string(AS_MAP_ENTRIES(v)[i].key, buf, len, cap);
                req_buf_append(buf, len, cap, ": ", 2);
                req_json_encode(*AS_MAP_ENTRIES(v)[i].value, buf, len, cap);
            }
            req_buf_char(buf, len, cap, '}'); break;
        default:
            req_buf_append(buf, len, cap, "null", 4); break;
    }
}

// ===========================================================================
// PLATFORM: Windows — WinHTTP
// ===========================================================================
// ===========================================================================
// Hardened HTTP client core (used by http_get/post/put/delete/post_json/request
// here, and by http_get_h/post_h/put_h/... in webi_lib.c)
//
// What changed in 0.018.1, and why (each of these was reproduced first):
//   * Only http:// and https:// URLs are accepted. curl used to fetch file:///etc/..., ftp://,
//     gopher:// ... for any URL it was handed (a local-file read when the URL came from a user).
//   * Nothing is passed to curl on its command line. The URL, headers and body go in on
//     curl's STDIN as a config file, so (a) API keys no longer show up in `ps`, (b) a URL that
//     starts with "-" is just a URL, never an option, (c) a body starting with "@" is sent
//     as text: with -d, curl uploaded the named LOCAL FILE instead.
//   * No shell is involved any more (fork + exec, not popen).
//   * Real timeouts (connect + whole transfer) and a cap on the response size.
//   * The HTTP status is read from a per-request random marker that a server cannot guess
//     or forge (it used to be a fixed string, so a server could say "200" for a 500).
//   * Header lines and the method are validated (no CR/LF/control characters, token names);
//     curl's URL globbing ([1-3], {a,b}) is switched off; ~/.curlrc is ignored.
//   * Failures carry an "error" message in the result map instead of just status 0.
// ===========================================================================

#include <ctype.h>
#ifdef _WIN32
#  define strncasecmp _strnicmp
#else
#  include <strings.h>
#  include <unistd.h>
#  include <fcntl.h>
#  include <poll.h>
#  include <signal.h>
#  include <errno.h>
#  include <time.h>
#  include <sys/types.h>
#  include <sys/wait.h>
#  include <sys/stat.h>
#endif

// ---- settings --------------------------------------------------------------
static struct { int timeout_s, connect_s; size_t max_resp, max_req; } g_http =
    { 60, 10, 32u * 1024u * 1024u, 32u * 1024u * 1024u };

#define KH_HTTP_MAX_URL      8192
#define KH_HTTP_MAX_HEADERS  100
#define KH_HTTP_MAX_HDR_LEN  8192
#define KH_HTTP_INLINE_BODY  (64 * 1024)   /* larger bodies go through a private temp file */

// ---- small growable buffer -------------------------------------------------
typedef struct { char *p; size_t len, cap; } kh_buf;

static int kh_buf_add(kh_buf *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 256;
        while (nc < b->len + n + 1) nc *= 2;
        char *np = realloc(b->p, nc);
        if (!np) return 0;
        b->p = np; b->cap = nc;
    }
    if (n) memcpy(b->p + b->len, s, n);
    b->len += n; b->p[b->len] = '\0';
    return 1;
}
static int kh_buf_str(kh_buf *b, const char *s) { return kh_buf_add(b, s, strlen(s)); }
static void kh_buf_free(kh_buf *b) { free(b->p); b->p = NULL; b->len = b->cap = 0; }

// ---- validation ------------------------------------------------------------
static int kh_is_tchar(unsigned char c) {
    if (c == 0) return 0;
    if (isalnum(c)) return 1;
    return strchr("!#$%&'*+-.^_`|~", c) != NULL;
}

static int kh_valid_method(const char *m) {
    size_t n = m ? strlen(m) : 0;
    if (n == 0 || n > 16) return 0;
    for (size_t i = 0; i < n; i++) if (m[i] < 'A' || m[i] > 'Z') return 0;
    return 1;
}

static void kh_set_err(char *err, size_t el, const char *msg) {
    if (err && el) { strncpy(err, msg, el - 1); err[el - 1] = '\0'; }
}

// http:// or https:// only, no whitespace/control characters/backslashes, a host present.
static int kh_valid_url(const char *url, char *err, size_t el) {
    if (!url) { kh_set_err(err, el, "no URL given"); return 0; }
    size_t n = strlen(url);
    if (n > KH_HTTP_MAX_URL) { kh_set_err(err, el, "URL is longer than 8192 bytes"); return 0; }
    size_t off = 0;
    if (strncasecmp(url, "https://", 8) == 0) off = 8;
    else if (strncasecmp(url, "http://", 7) == 0) off = 7;
    else { kh_set_err(err, el, "only http:// and https:// URLs are allowed"); return 0; }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c == 0x7f || c == '\\') {
            kh_set_err(err, el, "the URL contains a space, control character or backslash (percent-encode it with url_encode)");
            return 0;
        }
    }
    if (url[off] == '\0' || url[off] == '/' || url[off] == '?' || url[off] == '#' || url[off] == ':') {
        kh_set_err(err, el, "the URL has no host name");
        return 0;
    }
    return 1;
}

static int kh_name_is(const char *line, size_t nlen, const char *want) {
    if (strlen(want) != nlen) return 0;
    for (size_t i = 0; i < nlen; i++) if (tolower((unsigned char)line[i]) != want[i]) return 0;
    return 1;
}

// "Name: value": a token name, a value with no control characters (tab is fine), and
// not one of the headers that frame the request itself.
static int kh_valid_header(const char *line, char *err, size_t el) {
    const char *colon = strchr(line, ':');
    if (!colon || colon == line) { kh_set_err(err, el, "a header must look like 'Name: value'"); return 0; }
    size_t nlen = (size_t)(colon - line);
    for (size_t i = 0; i < nlen; i++)
        if (!kh_is_tchar((unsigned char)line[i])) { kh_set_err(err, el, "invalid character in a header name"); return 0; }
    size_t vlen = strlen(colon + 1);
    if (vlen > KH_HTTP_MAX_HDR_LEN) { kh_set_err(err, el, "a header value is longer than 8192 bytes"); return 0; }
    for (const char *p = colon + 1; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if ((c < 0x20 && c != '\t') || c == 0x7f) {
            kh_set_err(err, el, "a header value may not contain CR, LF or other control characters");
            return 0;
        }
    }
    if (kh_name_is(line, nlen, "content-length") || kh_name_is(line, nlen, "transfer-encoding") ||
        kh_name_is(line, nlen, "connection")) {
        kh_set_err(err, el, "Content-Length, Transfer-Encoding and Connection are set by the client and cannot be overridden");
        return 0;
    }
    return 1;
}

// ---- header list -------------------------------------------------------------
typedef struct { char **v; int n; } kh_hdrs;

static void kh_hdrs_free(kh_hdrs *h) {
    for (int i = 0; i < h->n; i++) free(h->v[i]);
    free(h->v); h->v = NULL; h->n = 0;
}
static int kh_hdrs_add(kh_hdrs *h, const char *line, char *err, size_t el) {
    if (h->n >= KH_HTTP_MAX_HEADERS) { kh_set_err(err, el, "too many headers (limit 100)"); return 0; }
    if (!kh_valid_header(line, err, el)) return 0;
    char **nv = realloc(h->v, sizeof(char *) * (size_t)(h->n + 1));
    if (!nv) { kh_set_err(err, el, "out of memory"); return 0; }
    h->v = nv;
    h->v[h->n] = strdup(line);
    if (!h->v[h->n]) { kh_set_err(err, el, "out of memory"); return 0; }
    h->n++;
    return 1;
}
static int kh_hdrs_has(const kh_hdrs *h, const char *lname) {
    for (int i = 0; i < h->n; i++) {
        const char *c = strchr(h->v[i], ':');
        if (c && kh_name_is(h->v[i], (size_t)(c - h->v[i]), lname)) return 1;
    }
    return 0;
}
// "A: 1\r\nB: 2" (or \n separated) -> list. Blank lines are skipped.
static int kh_hdrs_from_string(kh_hdrs *h, const char *s, char *err, size_t el) {
    if (!s) return 1;
    const char *p = s;
    while (*p) {
        const char *e = p;
        while (*e && *e != '\n') e++;
        size_t len = (size_t)(e - p);
        if (len && p[len - 1] == '\r') len--;
        size_t a = 0;
        while (a < len && (p[a] == ' ' || p[a] == '\t')) a++;
        if (a < len) {
            char *line = malloc(len + 1);
            if (!line) { kh_set_err(err, el, "out of memory"); return 0; }
            memcpy(line, p, len); line[len] = '\0';
            int ok = kh_hdrs_add(h, line, err, el);
            free(line);
            if (!ok) return 0;
        }
        p = *e ? e + 1 : e;
    }
    return 1;
}
static int kh_hdrs_from_map(kh_hdrs *h, Value headers, char *err, size_t el) {
    if (headers.type != VAL_MAP) return 1;
    for (int i = 0; i < AS_MAP_COUNT(headers); i++) {
        const char *k = AS_MAP_ENTRIES(headers)[i].key;
        Value *v = AS_MAP_ENTRIES(headers)[i].value;
        char num[64]; const char *val = "";
        if (v && v->type == VAL_STRING) val = v->as.string;
        else if (v && v->type == VAL_NUMBER) { snprintf(num, sizeof(num), "%.15g", v->as.number); val = num; }
        else if (v && v->type == VAL_BOOL) val = v->as.boolean ? "true" : "false";
        size_t need = strlen(k) + strlen(val) + 3;
        char *line = malloc(need);
        if (!line) { kh_set_err(err, el, "out of memory"); return 0; }
        snprintf(line, need, "%s: %s", k, val);
        int ok = kh_hdrs_add(h, line, err, el);
        free(line);
        if (!ok) return 0;
    }
    return 1;
}

// ---- request / result ------------------------------------------------------
typedef struct {
    const char *method, *url, *body;
    size_t body_len;
    const kh_hdrs *hdrs;
} kh_http_req;

typedef struct {
    long status;
    char *body;          // malloc'd, NUL terminated
    char error[300];
} kh_http_res;

static Value kh_result_value(long status, const char *body, const char *error) {
    Value m = make_response(status, body, status >= 200 && status < 300);
    if (error && *error) map_set(&m, "error", value_string(error));
    return m;
}

static void kh_http_perform(const kh_http_req *rq, kh_http_res *rs);   // platform specific, below

static Value kh_http_call(const char *method, const char *url, const char *body, kh_hdrs *hdrs) {
    char err[300] = "";
    if (!kh_valid_method(method)) return kh_result_value(0, "", "invalid HTTP method (use upper-case letters, e.g. GET)");
    if (!kh_valid_url(url, err, sizeof(err))) return kh_result_value(0, "", err);
    size_t blen = body ? strlen(body) : 0;
    if (strcmp(method, "HEAD") == 0) { body = NULL; blen = 0; }
    if (blen > g_http.max_req) return kh_result_value(0, "", "request body is larger than max_request_bytes (see http_configure)");
    if (body && !kh_hdrs_has(hdrs, "content-type")) {
        if (!kh_hdrs_add(hdrs, "Content-Type: application/x-www-form-urlencoded", err, sizeof(err)))
            return kh_result_value(0, "", err);
    }
    kh_http_req rq = { method, url, body, blen, hdrs };
    kh_http_res rs; memset(&rs, 0, sizeof(rs));
    kh_http_perform(&rq, &rs);
    Value v = kh_result_value(rs.status, rs.body ? rs.body : "", rs.error[0] ? rs.error : NULL);
    free(rs.body);
    return v;
}

// For webi_lib.c: headers as one "A: 1\r\nB: 2" string, plus an optional first header.
Value kh_http_call_strings(const char *method, const char *url, const char *body,
                           const char *ctype, const char *header_string) {
    char err[300] = "";
    kh_hdrs h = { NULL, 0 };
    Value out;
    if ((ctype && !kh_hdrs_add(&h, ctype, err, sizeof(err))) ||
        !kh_hdrs_from_string(&h, header_string, err, sizeof(err))) {
        out = kh_result_value(0, "", err);
    } else {
        out = kh_http_call(method, url, body, &h);
    }
    kh_hdrs_free(&h);
    return out;
}

static Value kh_http_call_map(const char *method, const char *url, const char *body, Value headers) {
    char err[300] = "";
    kh_hdrs h = { NULL, 0 };
    Value out;
    if (!kh_hdrs_from_map(&h, headers, err, sizeof(err))) out = kh_result_value(0, "", err);
    else out = kh_http_call(method, url, body, &h);
    kh_hdrs_free(&h);
    return out;
}


// ===========================================================================
// FTP / FTPS / SFTP / SMTP through curl  (natives _curl_ftp, _curl_smtp)
//
// Same strategy as the HTTP core: curl runs without a shell, its whole configuration (URL,
// credentials, file names) travels on its stdin, so nothing secret appears in `ps`; the protocol
// is pinned to the one in the URL; TLS is REQUIRED for plain ftp:// and smtp:// (curl upgrades
// the connection and refuses to continue without it) unless the caller passes allow_plaintext;
// certificates are always verified (a self-signed server needs opts.ca_cert, there is no
// "insecure" switch); credentials inside the URL are refused; FTP passive-mode server addresses
// are ignored (ftp-skip-pasv-ip: stops a hostile server from redirecting the data connection
// to another machine); every transfer has a connect and total timeout and a size cap.
// ===========================================================================
static int kt_cfg_str(kh_buf *b, const char *key, const char *val) {
    if (!kh_buf_str(b, key) || !kh_buf_str(b, " = \"")) return 0;
    for (const char *q = val; *q; q++) {
        int ok;
        switch (*q) {
            case '\\': ok = kh_buf_str(b, "\\\\"); break;
            case '"':  ok = kh_buf_str(b, "\\\""); break;
            case '\n': ok = kh_buf_str(b, "\\n");  break;
            case '\r': ok = kh_buf_str(b, "\\r");  break;
            case '\t': ok = kh_buf_str(b, "\\t");  break;
            case '\v': ok = kh_buf_str(b, "\\v");  break;
            default:   ok = kh_buf_add(b, q, 1);   break;
        }
        if (!ok) return 0;
    }
    return kh_buf_str(b, "\"\n");
}
static int kt_cfg_num(kh_buf *b, const char *key, long v) {
    char t[64]; snprintf(t, sizeof(t), "%s = %ld\n", key, v);
    return kh_buf_str(b, t);
}
// printable text only (no control characters, which would let a value smuggle protocol commands)
static int kt_clean(const char *s, size_t maxlen) {
    if (!s) return 0;
    size_t n = strlen(s);
    if (n == 0 || n > maxlen) return 0;
    for (size_t i = 0; i < n; i++) { unsigned char c = (unsigned char)s[i]; if (c < 0x20 || c == 0x7f) return 0; }
    return 1;
}
// URL with one of the allowed schemes, a host, no whitespace/backslash, and NO user:pass@ part.
// Returns the length of the scheme (e.g. 3 for "ftp"), or 0 after filling err.
static int kt_url_scheme(const char *url, const char *const *schemes, char *err, size_t el) {
    if (!url || !kt_clean(url, KH_HTTP_MAX_URL)) { kh_set_err(err, el, "invalid URL (empty, too long, or contains control characters)"); return 0; }
    int sl = 0;
    for (const char *const *sc = schemes; *sc; sc++) {
        size_t l = strlen(*sc);
        if (strncasecmp(url, *sc, l) == 0 && strncmp(url + l, "://", 3) == 0) { sl = (int)l; break; }
    }
    if (!sl) { kh_set_err(err, el, "unsupported URL scheme for this function"); return 0; }
    const char *auth = url + sl + 3;
    size_t alen = strcspn(auth, "/?#");
    if (alen == 0) { kh_set_err(err, el, "the URL has no host name"); return 0; }
    for (size_t i = 0; i < alen; i++)
        if (auth[i] == '@') { kh_set_err(err, el, "do not put user:password in the URL; pass the credentials separately"); return 0; }
    for (const char *c = url; *c; c++) if (*c == ' ' || *c == '\\') { kh_set_err(err, el, "the URL contains a space or backslash (percent-encode it)"); return 0; }
    return sl;
}
// a single mailbox for MAIL FROM / RCPT TO: no spaces, no angle brackets/quotes/commas, one @
static int kt_valid_mailbox(const char *a) {
    if (!kt_clean(a, 254) || strlen(a) < 3 || a[0] == '-') return 0;
    int at = 0;
    for (const char *c = a; *c; c++) {
        if (*c == '@') at++;
        if (*c == ' ' || *c == '<' || *c == '>' || *c == '"' || *c == ',' || *c == ';' || *c == '(' || *c == ')' || *c == '\\' || *c == ':') return 0;
    }
    return at == 1 && a[0] != '@' && a[strlen(a) - 1] != '@';
}
// run curl with `cfg` on stdin. Returns 1 when curl exited 0. `out` collects stdout (capped).
static int kt_run(const kh_buf *cfg, int timeout_s, size_t max_out, kh_buf *out, char *err, size_t el);
// run `argv` (no shell) with `in` on its stdin; collects stdout (capped) and the first bytes of stderr.
// Returns 1 if the program ran to completion (its exit status is in *code), 0 if it could not be started,
// timed out (killed) or printed too much; err explains. `argv[0]` is looked up on PATH.
static int kt_grace_s = 5;   // extra seconds on top of timeout_s (exec() sets 0 for an exact limit)
static int kt_spawn(char *const argv[], const char *in, size_t inlen, int timeout_s, size_t max_out,
                    kh_buf *out, kh_buf *errb, int *code, char *err, size_t el);

#ifdef _WIN32
// ===========================================================================
// Windows: WinHTTP
// (not exercised by the Linux test-suite; compile-checked only. WinHTTP only
// speaks http/https, never follows redirects here, verifies certificates, and
// has no command line, so the curl-specific protections do not apply.)
// ===========================================================================
static wchar_t *kh_utf8_to_w(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = malloc((size_t)n * sizeof(wchar_t));
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static void kh_http_perform(const kh_http_req *rq, kh_http_res *rs) {
    wchar_t *wurl = kh_utf8_to_w(rq->url), *wmethod = kh_utf8_to_w(rq->method);
    wchar_t *whost = NULL, *wpath = NULL;
    HINTERNET hs = NULL, hc = NULL, hr = NULL;
    ULONGLONG t0 = GetTickCount64(), limit_ms = (ULONGLONG)g_http.timeout_s * 1000ULL;
    char *buf = NULL; size_t total = 0, cap = 0;

    if (!wurl || !wmethod) { kh_set_err(rs->error, sizeof(rs->error), "out of memory"); goto done; }

    URL_COMPONENTS uc; memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = (DWORD)-1; uc.dwUrlPathLength = (DWORD)-1; uc.dwExtraInfoLength = (DWORD)-1;
    uc.dwSchemeLength = (DWORD)-1;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc) || !uc.lpszHostName || uc.dwHostNameLength == 0) {
        kh_set_err(rs->error, sizeof(rs->error), "could not parse the URL"); goto done;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) {
        kh_set_err(rs->error, sizeof(rs->error), "only http:// and https:// URLs are allowed"); goto done;
    }
    whost = malloc(((size_t)uc.dwHostNameLength + 1) * sizeof(wchar_t));
    wpath = malloc(((size_t)uc.dwUrlPathLength + (size_t)uc.dwExtraInfoLength + 2) * sizeof(wchar_t));
    if (!whost || !wpath) { kh_set_err(rs->error, sizeof(rs->error), "out of memory"); goto done; }
    memcpy(whost, uc.lpszHostName, (size_t)uc.dwHostNameLength * sizeof(wchar_t));
    whost[uc.dwHostNameLength] = L'\0';
    size_t pl = 0;
    if (uc.dwUrlPathLength) { memcpy(wpath, uc.lpszUrlPath, (size_t)uc.dwUrlPathLength * sizeof(wchar_t)); pl = uc.dwUrlPathLength; }
    else { wpath[0] = L'/'; pl = 1; }
    if (uc.dwExtraInfoLength) { memcpy(wpath + pl, uc.lpszExtraInfo, (size_t)uc.dwExtraInfoLength * sizeof(wchar_t)); pl += uc.dwExtraInfoLength; }
    wpath[pl] = L'\0';

    hs = WinHttpOpen(L"Kosh/1.2", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hs) { kh_set_err(rs->error, sizeof(rs->error), "WinHttpOpen failed"); goto done; }
    WinHttpSetTimeouts(hs, g_http.connect_s * 1000, g_http.connect_s * 1000, g_http.timeout_s * 1000, g_http.timeout_s * 1000);
    hc = WinHttpConnect(hs, whost, uc.nPort, 0);
    if (!hc) { kh_set_err(rs->error, sizeof(rs->error), "could not connect"); goto done; }
    hr = WinHttpOpenRequest(hc, wmethod, wpath, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                            uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!hr) { kh_set_err(rs->error, sizeof(rs->error), "WinHttpOpenRequest failed"); goto done; }
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(hr, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));

    for (int i = 0; i < rq->hdrs->n; i++) {
        wchar_t *wh = kh_utf8_to_w(rq->hdrs->v[i]);
        if (wh) { WinHttpAddRequestHeaders(hr, wh, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE); free(wh); }
    }
    DWORD blen = (DWORD)rq->body_len;
    if (!WinHttpSendRequest(hr, WINHTTP_NO_ADDITIONAL_HEADERS, 0, (LPVOID)rq->body, blen, blen, 0) ||
        !WinHttpReceiveResponse(hr, NULL)) {
        DWORD ec = GetLastError();
        if (ec == ERROR_WINHTTP_TIMEOUT) kh_set_err(rs->error, sizeof(rs->error), "timed out");
        else snprintf(rs->error, sizeof(rs->error), "request failed (WinHTTP error %lu)", (unsigned long)ec);
        goto done;
    }
    DWORD code = 0, csz = sizeof(code);
    WinHttpQueryHeaders(hr, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &csz, WINHTTP_NO_HEADER_INDEX);
    rs->status = (long)code;
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hr, &avail) && avail > 0) {
        if (GetTickCount64() - t0 > limit_ms) { kh_set_err(rs->error, sizeof(rs->error), "timed out"); break; }
        if (total + avail > g_http.max_resp) { kh_set_err(rs->error, sizeof(rs->error), "response is larger than max_response_bytes (see http_configure)"); break; }
        if (total + avail + 1 > cap) {
            size_t nc = cap ? cap * 2 : 8192;
            while (nc < total + avail + 1) nc *= 2;
            char *nb = realloc(buf, nc);
            if (!nb) { kh_set_err(rs->error, sizeof(rs->error), "out of memory"); break; }
            buf = nb; cap = nc;
        }
        DWORD got = 0;
        if (!WinHttpReadData(hr, buf + total, avail, &got) || got == 0) break;
        total += got;
    }
done:
    if (buf) buf[total] = '\0';
    rs->body = buf ? buf : strdup("");
    if (hr) WinHttpCloseHandle(hr);
    if (hc) WinHttpCloseHandle(hc);
    if (hs) WinHttpCloseHandle(hs);
    free(wurl); free(wmethod); free(whost); free(wpath);
    if (rs->status == 0 && !rs->error[0]) kh_set_err(rs->error, sizeof(rs->error), "no response");
}


// ---- program runner (Windows) ----------------------------------------------------------------------
// Not exercised by the Linux test-suite (compile-checked only). Arguments are quoted for CreateProcess;
// the output is polled with a hard deadline so a stuck program is killed.
static int kt_quote_arg(kh_buf *b, const char *a) {
    if (!kh_buf_add(b, "\"", 1)) return 0;
    size_t bs = 0;
    for (const char *q = a; *q; q++) {
        if (*q == '\\') { bs++; continue; }
        if (*q == '"') { for (size_t i = 0; i < bs * 2 + 1; i++) if (!kh_buf_add(b, "\\", 1)) return 0; bs = 0; if (!kh_buf_add(b, "\"", 1)) return 0; continue; }
        for (size_t i = 0; i < bs; i++) if (!kh_buf_add(b, "\\", 1)) return 0;
        bs = 0;
        if (!kh_buf_add(b, q, 1)) return 0;
    }
    for (size_t i = 0; i < bs * 2; i++) if (!kh_buf_add(b, "\\", 1)) return 0;
    return kh_buf_add(b, "\"", 1);
}

static int kt_spawn(char *const argv[], const char *in, size_t inlen, int timeout_s, size_t max_out,
                    kh_buf *out, kh_buf *errb, int *code_out, char *err, size_t el) {
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL, er_r = NULL, er_w = NULL;
    if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0) || !CreatePipe(&er_r, &er_w, &sa, 0)) {
        kh_set_err(err, el, "CreatePipe failed"); return 0;
    }
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(er_r, HANDLE_FLAG_INHERIT, 0);
    kh_buf cl = { NULL, 0, 0 };
    for (int i = 0; argv[i]; i++) {
        if (i && !kh_buf_add(&cl, " ", 1)) { kh_buf_free(&cl); kh_set_err(err, el, "out of memory"); return 0; }
        if (i == 0) { if (!kh_buf_str(&cl, argv[i])) { kh_buf_free(&cl); kh_set_err(err, el, "out of memory"); return 0; } }
        else if (!kt_quote_arg(&cl, argv[i])) { kh_buf_free(&cl); kh_set_err(err, el, "out of memory"); return 0; }
    }
    if (!kh_buf_add(&cl, "\0", 1)) { kh_buf_free(&cl); kh_set_err(err, el, "out of memory"); return 0; }
    STARTUPINFOA si; memset(&si, 0, sizeof(si));
    si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r; si.hStdOutput = out_w; si.hStdError = er_w;
    PROCESS_INFORMATION pi; memset(&pi, 0, sizeof(pi));
    BOOL created = CreateProcessA(NULL, cl.p, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    kh_buf_free(&cl);
    if (!created) {
        CloseHandle(in_r); CloseHandle(in_w); CloseHandle(out_r); CloseHandle(out_w); CloseHandle(er_r); CloseHandle(er_w);
        kh_set_err(err, el, "the program was not found on PATH");
        return 0;
    }
    CloseHandle(in_r); CloseHandle(out_w); CloseHandle(er_w);
    DWORD w = 0; size_t off = 0;
    while (off < inlen) {                                      // small inputs (config / stdin): written before reading
        if (!WriteFile(in_w, in + off, (DWORD)(inlen - off), &w, NULL) || w == 0) break;
        off += w;
    }
    CloseHandle(in_w);
    int killed = 0, too_big = 0;
    ULONGLONG t0 = GetTickCount64(), deadline = (ULONGLONG)(timeout_s + kt_grace_s) * 1000ULL;
    for (;;) {
        DWORD avail = 0, rd = 0; char tmp[8192]; int progressed = 0;
        if (PeekNamedPipe(out_r, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            if (ReadFile(out_r, tmp, (DWORD)(avail < sizeof tmp ? avail : sizeof tmp), &rd, NULL) && rd > 0) {
                progressed = 1;
                if (out->len + rd > max_out) too_big = 1; else kh_buf_add(out, tmp, rd);
            }
        }
        avail = 0;
        if (PeekNamedPipe(er_r, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            if (ReadFile(er_r, tmp, (DWORD)(avail < sizeof tmp ? avail : sizeof tmp), &rd, NULL) && rd > 0) {
                progressed = 1;
                if (errb->len < 2048) kh_buf_add(errb, tmp, rd);
            }
        }
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0 && !progressed) break;
        if (GetTickCount64() - t0 >= deadline) { TerminateProcess(pi.hProcess, 1); killed = 1; snprintf(err, el, "timed out (stopped after %d seconds)", timeout_s); break; }
        if (!progressed) Sleep(10);
    }
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(out_r); CloseHandle(er_r);
    if (killed) return 0;
    if (too_big) { kh_set_err(err, el, "output is larger than the allowed maximum"); return 0; }
    *code_out = (int)code;
    return 1;
}

static int kt_run(const kh_buf *cfg, int timeout_s, size_t max_out, kh_buf *out, char *err, size_t el) {
    char *argv[] = { (char *)"curl.exe", (char *)"-q", (char *)"--config", (char *)"-", NULL };
    kh_buf errb = { NULL, 0, 0 };
    int code = -1;
    int ran = kt_spawn(argv, cfg->p, cfg->len, timeout_s, max_out, out, &errb, &code, err, el);
    int ok = 0;
    if (!ran) {
        if (strstr(err, "was not found")) kh_set_err(err, el, "curl.exe was not found: Kosh uses curl for FTP/SFTP/SMTP (it ships with Windows 10 and later)");
    } else if (code == 0) ok = 1;
    else if (errb.p && errb.len) {
        size_t l = 0;
        while (l < errb.len && errb.p[l] != '\n' && l < el - 1) l++;
        memcpy(err, errb.p, l); err[l] = '\0';
    } else snprintf(err, el, "curl failed (exit code %d)", code);
    kh_buf_free(&errb);
    return ok;
}
#else  // !_WIN32
// ===========================================================================
// POSIX: curl in a child process, configured over its stdin
// ===========================================================================
static int kh_random_hex(char *out, size_t nbytes) {      // out gets nbytes*2 hex chars + NUL
    unsigned char r[32];
    if (nbytes > sizeof(r)) nbytes = sizeof(r);
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return 0;
    size_t got = 0;
    while (got < nbytes) { ssize_t n = read(fd, r + got, nbytes - got); if (n <= 0) { close(fd); return 0; } got += (size_t)n; }
    close(fd);
    for (size_t i = 0; i < nbytes; i++) snprintf(out + i * 2, 3, "%02x", r[i]);
    return 1;
}

// key = "value" with the escapes curl's config parser understands
static int kh_cfg_str(kh_buf *b, const char *key, const char *val, size_t vlen) {
    if (!kh_buf_str(b, key) || !kh_buf_str(b, " = \"")) return 0;
    for (size_t i = 0; i < vlen; i++) {
        char c = val[i];
        int ok;
        switch (c) {
            case '\\': ok = kh_buf_str(b, "\\\\"); break;
            case '"':  ok = kh_buf_str(b, "\\\""); break;
            case '\n': ok = kh_buf_str(b, "\\n");  break;
            case '\r': ok = kh_buf_str(b, "\\r");  break;
            case '\t': ok = kh_buf_str(b, "\\t");  break;
            case '\v': ok = kh_buf_str(b, "\\v");  break;
            default:   ok = kh_buf_add(b, &c, 1);   break;
        }
        if (!ok) return 0;
    }
    return kh_buf_str(b, "\"\n");
}
static int kh_cfg_num(kh_buf *b, const char *key, long v) {
    char t[64]; snprintf(t, sizeof(t), "%s = %ld\n", key, v);
    return kh_buf_str(b, t);
}

static void kh_set_nonblock(int fd) { int fl = fcntl(fd, F_GETFL, 0); if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK); }

static void kh_http_perform(const kh_http_req *rq, kh_http_res *rs) {
    char marker[48], hex[17];
    if (!kh_random_hex(hex, 8)) { kh_set_err(rs->error, sizeof(rs->error), "no secure random source available"); rs->body = strdup(""); return; }
    snprintf(marker, sizeof(marker), "__KH_%s__", hex);

    signal(SIGPIPE, SIG_IGN);

    // ---- build the curl config ----
    kh_buf cfg = { NULL, 0, 0 };
    char tmpname[512] = "";
    int ok = 1;
    ok = ok && kh_cfg_str(&cfg, "url", rq->url, strlen(rq->url));
    if (strcmp(rq->method, "HEAD") == 0) ok = ok && kh_buf_str(&cfg, "head\n");
    else ok = ok && kh_cfg_str(&cfg, "request", rq->method, strlen(rq->method));
    for (int i = 0; ok && i < rq->hdrs->n; i++) ok = kh_cfg_str(&cfg, "header", rq->hdrs->v[i], strlen(rq->hdrs->v[i]));
    if (ok && rq->body) {
        if (rq->body_len <= KH_HTTP_INLINE_BODY) {
            ok = kh_cfg_str(&cfg, "data-raw", rq->body, rq->body_len);
        } else {                                   // big body: a private (0600) temp file we create and delete
            const char *td = getenv("TMPDIR"); if (!td || !*td) td = "/tmp";
            snprintf(tmpname, sizeof(tmpname), "%s/kosh_body_XXXXXX", td);
            int fd = mkstemp(tmpname);
            if (fd < 0) { kh_set_err(rs->error, sizeof(rs->error), "could not create a temporary file for the request body"); kh_buf_free(&cfg); rs->body = strdup(""); tmpname[0] = '\0'; return; }
            size_t off = 0;
            while (off < rq->body_len) { ssize_t n = write(fd, rq->body + off, rq->body_len - off); if (n <= 0) break; off += (size_t)n; }
            close(fd);
            if (off != rq->body_len) { unlink(tmpname); kh_set_err(rs->error, sizeof(rs->error), "could not write the request body to a temporary file"); kh_buf_free(&cfg); rs->body = strdup(""); return; }
            char ref[560]; snprintf(ref, sizeof(ref), "@%s", tmpname);
            ok = kh_cfg_str(&cfg, "data-binary", ref, strlen(ref));
        }
    }
    ok = ok && kh_cfg_num(&cfg, "connect-timeout", g_http.connect_s)
            && kh_cfg_num(&cfg, "max-time", g_http.timeout_s)
            && kh_cfg_num(&cfg, "max-filesize", (long)g_http.max_resp)
            && kh_cfg_str(&cfg, "proto", "=http,https", 11)
            && kh_cfg_str(&cfg, "proto-redir", "=http,https", 11)
            && kh_buf_str(&cfg, "tlsv1.2\nsilent\nshow-error\ngloboff\n");
    if (ok) {
        char wo[96]; snprintf(wo, sizeof(wo), "\n%s%%{http_code}", marker);
        ok = kh_cfg_str(&cfg, "write-out", wo, strlen(wo));
    }
    if (!ok) { kh_set_err(rs->error, sizeof(rs->error), "out of memory"); kh_buf_free(&cfg); if (tmpname[0]) unlink(tmpname); rs->body = strdup(""); return; }

    // ---- start curl: no shell, config on stdin ----
    int pin[2], pout[2], perr[2];
    if (pipe(pin) != 0) { kh_set_err(rs->error, sizeof(rs->error), "pipe() failed"); goto fail_early; }
    if (pipe(pout) != 0) { close(pin[0]); close(pin[1]); kh_set_err(rs->error, sizeof(rs->error), "pipe() failed"); goto fail_early; }
    if (pipe(perr) != 0) { close(pin[0]); close(pin[1]); close(pout[0]); close(pout[1]); kh_set_err(rs->error, sizeof(rs->error), "pipe() failed"); goto fail_early; }
    pid_t pid = fork();
    if (pid < 0) {
        close(pin[0]); close(pin[1]); close(pout[0]); close(pout[1]); close(perr[0]); close(perr[1]);
        kh_set_err(rs->error, sizeof(rs->error), "fork() failed"); goto fail_early;
    }
    if (pid == 0) {
        dup2(pin[0], 0); dup2(pout[1], 1); dup2(perr[1], 2);
        long maxfd = sysconf(_SC_OPEN_MAX); if (maxfd < 0 || maxfd > 4096) maxfd = 4096;
        for (int fd = 3; fd < maxfd; fd++) close(fd);
        execlp("curl", "curl", "-q", "--config", "-", (char *)NULL);
        const char *m = "curl: not found";
        if (write(2, m, strlen(m)) < 0) { /* nothing to do */ }
        _exit(127);
    }
    close(pin[0]); close(pout[1]); close(perr[1]);
    kh_set_nonblock(pin[1]); kh_set_nonblock(pout[0]); kh_set_nonblock(perr[0]);

    kh_buf out = { NULL, 0, 0 }, errb = { NULL, 0, 0 };
    size_t woff = 0, out_cap = g_http.max_resp + 256;
    int out_open = 1, err_open = 1, in_open = 1, killed = 0;
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    long deadline_ms = ((long)g_http.timeout_s + 5) * 1000L;

    while (out_open || err_open) {
        struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
        long elapsed = (long)((now.tv_sec - t0.tv_sec) * 1000L + (now.tv_nsec - t0.tv_nsec) / 1000000L);
        if (elapsed >= deadline_ms) { kill(pid, SIGKILL); killed = 1; snprintf(rs->error, sizeof(rs->error), "timed out (the request was stopped after %d seconds)", g_http.timeout_s); break; }
        struct pollfd fds[3]; int nf = 0, ix_in = -1, ix_out = -1, ix_err = -1;
        if (in_open)  { ix_in = nf;  fds[nf].fd = pin[1];  fds[nf].events = POLLOUT; fds[nf].revents = 0; nf++; }
        if (out_open) { ix_out = nf; fds[nf].fd = pout[0]; fds[nf].events = POLLIN;  fds[nf].revents = 0; nf++; }
        if (err_open) { ix_err = nf; fds[nf].fd = perr[0]; fds[nf].events = POLLIN;  fds[nf].revents = 0; nf++; }
        int wait_ms = (int)((deadline_ms - elapsed) < 1000 ? (deadline_ms - elapsed) : 1000);
        int pr = poll(fds, (nfds_t)nf, wait_ms);
        if (pr < 0 && errno != EINTR) break;
        if (pr <= 0) continue;
        if (ix_in >= 0 && (fds[ix_in].revents & (POLLOUT | POLLERR | POLLHUP))) {
            ssize_t n = write(pin[1], cfg.p + woff, cfg.len - woff);
            if (n > 0) woff += (size_t)n;
            if (woff >= cfg.len || (n < 0 && errno != EAGAIN && errno != EINTR)) { close(pin[1]); in_open = 0; }
        }
        if (ix_out >= 0 && (fds[ix_out].revents & (POLLIN | POLLHUP | POLLERR))) {
            char tmp[16384];
            ssize_t n = read(pout[0], tmp, sizeof(tmp));
            if (n > 0) {
                if (out.len + (size_t)n > out_cap) { kill(pid, SIGKILL); killed = 1; kh_set_err(rs->error, sizeof(rs->error), "response is larger than max_response_bytes (see http_configure)"); break; }
                if (!kh_buf_add(&out, tmp, (size_t)n)) { kill(pid, SIGKILL); killed = 1; kh_set_err(rs->error, sizeof(rs->error), "out of memory"); break; }
            } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) { close(pout[0]); out_open = 0; }
        }
        if (ix_err >= 0 && (fds[ix_err].revents & (POLLIN | POLLHUP | POLLERR))) {
            char tmp[1024];
            ssize_t n = read(perr[0], tmp, sizeof(tmp));
            if (n > 0) { if (errb.len < 2048) kh_buf_add(&errb, tmp, (size_t)n); }
            else if (n == 0 || (errno != EAGAIN && errno != EINTR)) { close(perr[0]); err_open = 0; }
        }
    }
    if (in_open) close(pin[1]);
    if (out_open) close(pout[0]);
    if (err_open) close(perr[0]);
    int wst = 0;
    waitpid(pid, &wst, 0);
    kh_buf_free(&cfg);
    if (tmpname[0]) unlink(tmpname);

    // ---- read the status from OUR marker (the last one; a server cannot predict it) ----
    char needle[64]; snprintf(needle, sizeof(needle), "\n%s", marker);
    size_t nl = strlen(needle), pos = (size_t)-1;
    if (out.p && out.len >= nl + 1) {
        for (size_t i = out.len - nl; ; i--) {
            if (memcmp(out.p + i, needle, nl) == 0) { pos = i; break; }
            if (i == 0) break;
        }
    }
    int code = WIFEXITED(wst) ? WEXITSTATUS(wst) : -1;
    if (!killed && pos != (size_t)-1) {
        long st = 0;
        const char *d = out.p + pos + nl;
        while (*d >= '0' && *d <= '9' && st < 100000) { st = st * 10 + (*d - '0'); d++; }
        rs->status = st;
        char *b = malloc(pos + 1);
        if (b) { memcpy(b, out.p, pos); b[pos] = '\0'; rs->body = b; }
    }
    // If curl itself reports a failure, what we hold is NOT a complete response, even when an
    // HTTP status was printed: with --max-filesize curl stops early and still says "200",
    // which used to come back as a successful, silently truncated response.
    if (!killed && code != 0 && !rs->error[0]) {
        rs->status = 0;
        free(rs->body); rs->body = NULL;
        if (code == 127) kh_set_err(rs->error, sizeof(rs->error), "curl was not found: Kosh uses curl for HTTP requests; please install it");
        else if (code == 63) kh_set_err(rs->error, sizeof(rs->error), "response is larger than max_response_bytes (see http_configure)");
        else if (errb.p && errb.len) {
            size_t l = 0;
            while (l < errb.len && errb.p[l] != '\n' && l < sizeof(rs->error) - 1) l++;
            memcpy(rs->error, errb.p, l); rs->error[l] = '\0';
        } else snprintf(rs->error, sizeof(rs->error), "curl failed (exit code %d)", code);
    }
    if (!rs->body) rs->body = strdup("");
    if (rs->status == 0 && !rs->error[0]) kh_set_err(rs->error, sizeof(rs->error), "no response");
    kh_buf_free(&out); kh_buf_free(&errb);
    return;

fail_early:
    kh_buf_free(&cfg);
    if (tmpname[0]) unlink(tmpname);
    rs->body = strdup("");
}

// ---- program runner (POSIX): argv without a shell, stdin data, captured output, hard deadline ---------
static int kt_spawn(char *const argv[], const char *in, size_t inlen, int timeout_s, size_t max_out,
                    kh_buf *out, kh_buf *errb, int *code_out, char *err, size_t el) {
    signal(SIGPIPE, SIG_IGN);
    int pin[2], pout[2], perr[2];
    if (pipe(pin) != 0) { kh_set_err(err, el, "pipe() failed"); return 0; }
    if (pipe(pout) != 0) { close(pin[0]); close(pin[1]); kh_set_err(err, el, "pipe() failed"); return 0; }
    if (pipe(perr) != 0) { close(pin[0]); close(pin[1]); close(pout[0]); close(pout[1]); kh_set_err(err, el, "pipe() failed"); return 0; }
    pid_t pid = fork();
    if (pid < 0) { close(pin[0]); close(pin[1]); close(pout[0]); close(pout[1]); close(perr[0]); close(perr[1]); kh_set_err(err, el, "fork() failed"); return 0; }
    if (pid == 0) {
        dup2(pin[0], 0); dup2(pout[1], 1); dup2(perr[1], 2);
        long maxfd = sysconf(_SC_OPEN_MAX); if (maxfd < 0 || maxfd > 4096) maxfd = 4096;
        for (int fd = 3; fd < maxfd; fd++) close(fd);
        execvp(argv[0], argv);
        const char *m = "program not found";
        if (write(2, m, strlen(m)) < 0) { /* nothing to do */ }
        _exit(127);
    }
    close(pin[0]); close(pout[1]); close(perr[1]);
    kh_set_nonblock(pin[1]); kh_set_nonblock(pout[0]); kh_set_nonblock(perr[0]);
    size_t woff = 0;
    int out_open = 1, err_open = 1, in_open = 1, killed = 0, too_big = 0;
    if (inlen == 0) { close(pin[1]); in_open = 0; }
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    long deadline_ms = ((long)timeout_s + kt_grace_s) * 1000L;
    while (out_open || err_open) {
        struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
        long elapsed = (long)((now.tv_sec - t0.tv_sec) * 1000L + (now.tv_nsec - t0.tv_nsec) / 1000000L);
        if (elapsed >= deadline_ms) { kill(pid, SIGKILL); killed = 1; snprintf(err, el, "timed out (stopped after %d seconds)", timeout_s); break; }
        struct pollfd fds[3]; int nf = 0, ix_in = -1, ix_out = -1, ix_err = -1;
        if (in_open)  { ix_in = nf;  fds[nf].fd = pin[1];  fds[nf].events = POLLOUT; fds[nf].revents = 0; nf++; }
        if (out_open) { ix_out = nf; fds[nf].fd = pout[0]; fds[nf].events = POLLIN;  fds[nf].revents = 0; nf++; }
        if (err_open) { ix_err = nf; fds[nf].fd = perr[0]; fds[nf].events = POLLIN;  fds[nf].revents = 0; nf++; }
        int wait_ms = (int)((deadline_ms - elapsed) < 1000 ? (deadline_ms - elapsed) : 1000);
        int pr = poll(fds, (nfds_t)nf, wait_ms);
        if (pr < 0 && errno != EINTR) break;
        if (pr <= 0) continue;
        if (ix_in >= 0 && (fds[ix_in].revents & (POLLOUT | POLLERR | POLLHUP))) {
            ssize_t n = write(pin[1], in + woff, inlen - woff);
            if (n > 0) woff += (size_t)n;
            if (woff >= inlen || (n < 0 && errno != EAGAIN && errno != EINTR)) { close(pin[1]); in_open = 0; }
        }
        if (ix_out >= 0 && (fds[ix_out].revents & (POLLIN | POLLHUP | POLLERR))) {
            char tmp[16384];
            ssize_t n = read(pout[0], tmp, sizeof(tmp));
            if (n > 0) {
                if (out->len + (size_t)n > max_out) { too_big = 1; }          // keep draining, but stop storing
                else if (!kh_buf_add(out, tmp, (size_t)n)) { kill(pid, SIGKILL); killed = 1; kh_set_err(err, el, "out of memory"); break; }
            } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) { close(pout[0]); out_open = 0; }
        }
        if (ix_err >= 0 && (fds[ix_err].revents & (POLLIN | POLLHUP | POLLERR))) {
            char tmp[1024];
            ssize_t n = read(perr[0], tmp, sizeof(tmp));
            if (n > 0) { if (errb->len < 2048) kh_buf_add(errb, tmp, (size_t)n); }
            else if (n == 0 || (errno != EAGAIN && errno != EINTR)) { close(perr[0]); err_open = 0; }
        }
    }
    if (in_open) close(pin[1]);
    if (out_open) close(pout[0]);
    if (err_open) close(perr[0]);
    int wst = 0;
    waitpid(pid, &wst, 0);
    int code = WIFEXITED(wst) ? WEXITSTATUS(wst) : -1;
    if (killed) return 0;
    if (too_big) { kh_set_err(err, el, "output is larger than the allowed maximum"); return 0; }
    if (code == 127 && errb->len && strstr(errb->p, "program not found")) { kh_set_err(err, el, "the program was not found on PATH"); return 0; }
    *code_out = code;
    return 1;
}

static int kt_run(const kh_buf *cfg, int timeout_s, size_t max_out, kh_buf *out, char *err, size_t el) {
    char *argv[] = { (char *)"curl", (char *)"-q", (char *)"--config", (char *)"-", NULL };
    kh_buf errb = { NULL, 0, 0 };
    int code = -1;
    int ran = kt_spawn(argv, cfg->p, cfg->len, timeout_s, max_out, out, &errb, &code, err, el);
    int ok = 0;
    if (!ran) {
        if (strstr(err, "was not found")) kh_set_err(err, el, "curl was not found: Kosh uses curl for FTP/SFTP/SMTP; please install it");
    } else if (code == 0) ok = 1;
    else if (errb.p && errb.len) {
        size_t l = 0;
        while (l < errb.len && errb.p[l] != '\n' && l < el - 1) l++;
        memcpy(err, errb.p, l); err[l] = '\0';
    } else snprintf(err, el, "curl failed (exit code %d)", code);
    kh_buf_free(&errb);
    return ok;
}
#endif // !_WIN32

// ===========================================================================
// Natives (same on every platform)
// ===========================================================================
static int req_str_arg(Interpreter *interp, const char *fn, Value v, int idx) {
    if (v.type != VAL_STRING) {
        fprintf(stderr, "Runtime error: %s() argument %d must be a string\n", fn, idx);
        if (interp) interp->had_runtime_error = 1;
        return 0;
    }
    return 1;
}

void fn_http_get(Value *result, Interpreter *interp, int argc, Value *args) {
    if (!req_check(interp, "http_get", 1, argc) || !req_str_arg(interp, "http_get", args[0], 1)) { *result = value_nil(); return; }
    *result = kh_http_call_map("GET", args[0].as.string, NULL, value_nil());
}
void fn_http_post(Value *result, Interpreter *interp, int argc, Value *args) {
    if (!req_check(interp, "http_post", 2, argc) || !req_str_arg(interp, "http_post", args[0], 1) || !req_str_arg(interp, "http_post", args[1], 2)) { *result = value_nil(); return; }
    *result = kh_http_call_strings("POST", args[0].as.string, args[1].as.string, "Content-Type: application/x-www-form-urlencoded", NULL);
}
void fn_http_put(Value *result, Interpreter *interp, int argc, Value *args) {
    if (!req_check(interp, "http_put", 2, argc) || !req_str_arg(interp, "http_put", args[0], 1) || !req_str_arg(interp, "http_put", args[1], 2)) { *result = value_nil(); return; }
    *result = kh_http_call_strings("PUT", args[0].as.string, args[1].as.string, "Content-Type: application/x-www-form-urlencoded", NULL);
}
void fn_http_delete(Value *result, Interpreter *interp, int argc, Value *args) {
    if (!req_check(interp, "http_delete", 1, argc) || !req_str_arg(interp, "http_delete", args[0], 1)) { *result = value_nil(); return; }
    *result = kh_http_call_map("DELETE", args[0].as.string, NULL, value_nil());
}
void fn_http_post_json(Value *result, Interpreter *interp, int argc, Value *args) {
    if (!req_check(interp, "http_post_json", 2, argc) || !req_str_arg(interp, "http_post_json", args[0], 1)) { *result = value_nil(); return; }
    char *json_body = NULL; int jlen = 0, jcap = 0;
    req_json_encode(args[1], &json_body, &jlen, &jcap);
    *result = kh_http_call_strings("POST", args[0].as.string, json_body ? json_body : "{}", "Content-Type: application/json", NULL);
    free(json_body);
}
void fn_http_request(Value *result, Interpreter *interp, int argc, Value *args) {
    if (!req_check(interp, "http_request", 2, argc) || !req_str_arg(interp, "http_request", args[0], 1) || !req_str_arg(interp, "http_request", args[1], 2)) { *result = value_nil(); return; }
    const char *body = (argc > 2 && args[2].type == VAL_STRING) ? args[2].as.string : NULL;
    Value headers = (argc > 3 && args[3].type == VAL_MAP) ? args[3] : value_nil();
    *result = kh_http_call_map(args[0].as.string, args[1].as.string, body, headers);
}

// http_configure(options = {}) -> map of the settings now in force
//   timeout_seconds          1 .. 3600        60   whole request, connect included
//   connect_timeout_seconds  1 .. 600         10
//   max_response_bytes       1024 .. 2^30     32 MB
//   max_request_bytes        0 .. 2^30        32 MB
// Applies to every http_* function (including http_get_h and friends) from now on.
// An unknown key or an out-of-range value is an error and nothing is changed.
void fn_http_configure(Value *result, Interpreter *interp, int argc, Value *args) {
    struct { const char *key; double lo, hi; } spec[4] = {
        { "timeout_seconds", 1, 3600 }, { "connect_timeout_seconds", 1, 600 },
        { "max_response_bytes", 1024, 1073741824.0 }, { "max_request_bytes", 0, 1073741824.0 } };
    double nv[4]; int set[4] = {0, 0, 0, 0};
    if (argc >= 1) {
        if (args[0].type != VAL_MAP) {
            fprintf(stderr, "Runtime error: http_configure(options) expects a map\n");
            interp->had_runtime_error = 1; *result = value_nil(); return;
        }
        for (int i = 0; i < AS_MAP_COUNT(args[0]); i++) {
            const char *k = AS_MAP_ENTRIES(args[0])[i].key;
            Value *v = AS_MAP_ENTRIES(args[0])[i].value;
            int found = -1;
            for (int s = 0; s < 4; s++) if (strcmp(k, spec[s].key) == 0) found = s;
            if (found < 0) {
                fprintf(stderr, "Runtime error: http_configure: unknown option '%s' (valid: timeout_seconds, connect_timeout_seconds, max_response_bytes, max_request_bytes)\n", k);
                interp->had_runtime_error = 1; *result = value_nil(); return;
            }
            if (!v || v->type != VAL_NUMBER || v->as.number < spec[found].lo || v->as.number > spec[found].hi) {
                fprintf(stderr, "Runtime error: http_configure: '%s' must be a number between %.0f and %.0f\n", k, spec[found].lo, spec[found].hi);
                interp->had_runtime_error = 1; *result = value_nil(); return;
            }
            nv[found] = v->as.number; set[found] = 1;
        }
    }
    if (set[0]) g_http.timeout_s = (int)nv[0];
    if (set[1]) g_http.connect_s = (int)nv[1];
    if (set[2]) g_http.max_resp = (size_t)nv[2];
    if (set[3]) g_http.max_req = (size_t)nv[3];
    if (g_http.connect_s > g_http.timeout_s) g_http.connect_s = g_http.timeout_s;
    Value m = value_map_empty();
    map_set(&m, "timeout_seconds",         value_number((double)g_http.timeout_s));
    map_set(&m, "connect_timeout_seconds", value_number((double)g_http.connect_s));
    map_set(&m, "max_response_bytes",      value_number((double)g_http.max_resp));
    map_set(&m, "max_request_bytes",       value_number((double)g_http.max_req));
    *result = m;
}

// url_encode(text) -> percent-encodes everything except A-Z a-z 0-9 - . _ ~  (RFC 3986)
void fn_url_encode(Value *result, Interpreter *interp, int argc, Value *args) {
    if (!req_check(interp, "url_encode", 1, argc) || !req_str_arg(interp, "url_encode", args[0], 1)) { *result = value_nil(); return; }
    const char *s = args[0].as.string;
    size_t n = strlen(s);
    char *out = malloc(n * 3 + 1);
    if (!out) { *result = value_string(""); return; }
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') out[o++] = (char)c;
        else { snprintf(out + o, 4, "%%%02X", c); o += 3; }
    }
    out[o] = '\0';
    *result = value_string(out);
    free(out);
}

static int kh_hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// url_decode(text, plus_is_space = false) -> decodes %XX. A '%' not followed by two hex
// digits, and %00 (a NUL cannot live in a Kosh string), are left as written.
// With plus_is_space = true '+' becomes a space (query strings and HTML forms).
void fn_url_decode(Value *result, Interpreter *interp, int argc, Value *args) {
    if (!req_check(interp, "url_decode", 1, argc) || !req_str_arg(interp, "url_decode", args[0], 1)) { *result = value_nil(); return; }
    int plus = (argc >= 2 && args[1].type == VAL_BOOL && args[1].as.boolean);
    const char *s = args[0].as.string;
    size_t n = strlen(s);
    char *out = malloc(n + 1);
    if (!out) { *result = value_string(""); return; }
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '%') {
            int a = (i + 1 < n) ? kh_hexval((unsigned char)s[i + 1]) : -1;
            int b = (i + 2 < n) ? kh_hexval((unsigned char)s[i + 2]) : -1;
            if (a >= 0 && b >= 0 && (a * 16 + b) != 0) { out[o++] = (char)(a * 16 + b); i += 2; continue; }
        }
        out[o++] = (plus && s[i] == '+') ? ' ' : s[i];
    }
    out[o] = '\0';
    *result = value_string(out);
    free(out);
}

// ===========================================================================
// Registration
// ===========================================================================

// ===========================================================================
// _curl_ftp(op, url, user, pass, arg, opts) and _curl_smtp(url, user, pass, from, rcpts, message, opts)
// Result map: {"ok": bool, "body": string, "error": string}. They never raise a runtime error.
//   op: "upload"   url = ftp(s)/sftp URL of the remote FILE, arg = local file to send
//       "download" url = remote file, arg = local path to create (written to a temp file and renamed
//                  on success, so a failed transfer never leaves a partial file; an existing target
//                  is refused unless opts.overwrite)
//       "list"     url = remote DIRECTORY (ends in "/"), body = file names, one per line
//       "delete"   url = remote DIRECTORY (ends in "/"), arg = file name to remove
//   opts (all optional): timeout_s (1-3600, default 60), connect_s (1-120, default 10),
//        allow_plaintext (bool: permit an unencrypted ftp:// / smtp:// session, default false),
//        ca_cert (path of a CA certificate file to trust), max_bytes (download/list cap, default 32 MB),
//        overwrite (bool, download only)
// ===========================================================================
static Value kt_result(int ok, const char *body, const char *error) {
    Value m = value_map_empty();
    map_set(&m, "ok", value_bool(ok));
    map_set(&m, "body", value_string(body ? body : ""));
    map_set(&m, "error", value_string(error ? error : ""));
    return m;
}
static Value *kt_opt(Value opts, const char *key) { return (opts.type == VAL_MAP) ? map_get(&opts, key) : NULL; }
static int kt_opt_int(Value opts, const char *key, int dflt, int lo, int hi, int *out) {
    Value *v = kt_opt(opts, key);
    if (!v || v->type == VAL_NIL) { *out = dflt; return 1; }
    if (v->type != VAL_NUMBER || v->as.number != (double)(long)v->as.number || v->as.number < lo || v->as.number > hi) return 0;
    *out = (int)v->as.number; return 1;
}
static int kt_opt_bool(Value opts, const char *key) {
    Value *v = kt_opt(opts, key);
    return v && v->type == VAL_BOOL && v->as.boolean;
}
// common config lines; returns 0 on out-of-memory
static int kt_common_cfg(kh_buf *c, const char *scheme_eq, const char *user, const char *pass,
                         int connect_s, int timeout_s, int tls, const char *ca_cert) {
    int ok = kt_cfg_str(c, "proto", scheme_eq)
          && kt_cfg_num(c, "connect-timeout", connect_s)
          && kt_cfg_num(c, "max-time", timeout_s)
          && kh_buf_str(c, "silent\nshow-error\ngloboff\nno-netrc\n");
    if (ok && tls) ok = kh_buf_str(c, "tlsv1.2\n");
    if (ok && ca_cert) ok = kt_cfg_str(c, "cacert", ca_cert);
    if (ok && user) {
        size_t n = strlen(user) + 1 + (pass ? strlen(pass) : 0) + 1;
        char *up = malloc(n);
        if (!up) return 0;
        snprintf(up, n, "%s:%s", user, pass ? pass : "");
        ok = kt_cfg_str(c, "user", up);
        memset(up, 0, n); free(up);                                  // do not leave the password in freed heap
    }
    return ok;
}

static int kt_exists(const char *path) { FILE *f = fopen(path, "rb"); if (f) { fclose(f); return 1; } return 0; }

void fn_curl_ftp(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    char err[300] = "";
    if (argc != 6 || args[0].type != VAL_STRING || args[1].type != VAL_STRING) { *result = kt_result(0, "", "bad arguments"); return; }
    for (int i = 2; i <= 4; i++) if (args[i].type != VAL_NIL && args[i].type != VAL_STRING) { *result = kt_result(0, "", "bad arguments"); return; }
    const char *op = args[0].as.string, *url = args[1].as.string;
    const char *user = args[2].type == VAL_STRING ? args[2].as.string : NULL;
    const char *pass = args[3].type == VAL_STRING ? args[3].as.string : NULL;
    const char *arg  = args[4].type == VAL_STRING ? args[4].as.string : NULL;
    Value opts = args[5];
    static const char *schemes[] = { "ftps", "ftp", "sftp", NULL };         // "ftps" before "ftp": longest match first
    int sl = kt_url_scheme(url, schemes, err, sizeof err);
    if (!sl) { *result = kt_result(0, "", err); return; }
    int implicit_tls = (sl == 4 && strncasecmp(url, "ftps", 4) == 0);
    int is_sftp = (sl == 4 && strncasecmp(url, "sftp", 4) == 0);
    int explicit_tls_needed = (!implicit_tls && !is_sftp);
    int timeout_s, connect_s, max_bytes;
    if (!kt_opt_int(opts, "timeout_s", 60, 1, 3600, &timeout_s) || !kt_opt_int(opts, "connect_s", 10, 1, 120, &connect_s) ||
        !kt_opt_int(opts, "max_bytes", 32 * 1024 * 1024, 1, 1 << 30, &max_bytes)) { *result = kt_result(0, "", "bad option value (timeout_s 1-3600, connect_s 1-120, max_bytes 1-1073741824)"); return; }
    int allow_plain = kt_opt_bool(opts, "allow_plaintext");
    const char *ca = NULL;
    Value *cav = kt_opt(opts, "ca_cert");
    if (cav && cav->type == VAL_STRING) { if (!kt_clean(cav->as.string, 1000)) { *result = kt_result(0, "", "bad ca_cert path"); return; } ca = cav->as.string; }
    if (user && (!kt_clean(user, 256) || strchr(user, ':'))) { *result = kt_result(0, "", "invalid user name (control characters, ':' or too long)"); return; }
    if (pass && pass[0] && !kt_clean(pass, 256)) { *result = kt_result(0, "", "invalid password (control characters or too long)"); return; }
    int dir_url = url[strlen(url) - 1] == '/';

    kh_buf cfg = { NULL, 0, 0 }, out = { NULL, 0, 0 };
    char partname[1100] = "";
    char scheme_eq[16]; snprintf(scheme_eq, sizeof scheme_eq, "=%.*s", sl, url);
    for (char *q = scheme_eq; *q; q++) *q = (char)tolower((unsigned char)*q);
    int ok = kt_cfg_str(&cfg, "url", url);
    if (ok) ok = kt_common_cfg(&cfg, scheme_eq, user, pass, connect_s, timeout_s, !is_sftp, ca);
    if (ok && explicit_tls_needed && !allow_plain) ok = kh_buf_str(&cfg, "ssl-reqd\n");
    if (ok && !is_sftp) ok = kh_buf_str(&cfg, "ftp-skip-pasv-ip\n");
    if (!ok) { kh_buf_free(&cfg); *result = kt_result(0, "", "out of memory"); return; }

    if (strcmp(op, "upload") == 0) {
        if (dir_url || !arg || !kt_clean(arg, 1000)) { kh_buf_free(&cfg); *result = kt_result(0, "", "upload needs a remote file URL (not a directory) and a local file path"); return; }
        if (!kt_exists(arg)) { kh_buf_free(&cfg); *result = kt_result(0, "", "the local file does not exist or cannot be read"); return; }
        ok = kt_cfg_str(&cfg, "upload-file", arg);
    } else if (strcmp(op, "download") == 0) {
        if (dir_url || !arg || !kt_clean(arg, 1000)) { kh_buf_free(&cfg); *result = kt_result(0, "", "download needs a remote file URL (not a directory) and a local file path"); return; }
        if (kt_exists(arg) && !kt_opt_bool(opts, "overwrite")) { kh_buf_free(&cfg); *result = kt_result(0, "", "the local file already exists (pass overwrite: true to replace it)"); return; }
        char hex[17] = "0";
#ifndef _WIN32
        if (!kh_random_hex(hex, 8)) { kh_buf_free(&cfg); *result = kt_result(0, "", "no secure random source available"); return; }
#else
        snprintf(hex, sizeof hex, "%08lx", (unsigned long)GetTickCount64());
#endif
        snprintf(partname, sizeof partname, "%s.part-%s", arg, hex);
        ok = kt_cfg_str(&cfg, "output", partname) && kt_cfg_num(&cfg, "max-filesize", max_bytes);
    } else if (strcmp(op, "list") == 0) {
        if (!dir_url) { kh_buf_free(&cfg); *result = kt_result(0, "", "list needs a directory URL ending in \"/\""); return; }
        ok = kh_buf_str(&cfg, "list-only\n");
    } else if (strcmp(op, "delete") == 0) {
        if (!dir_url || !arg || !kt_clean(arg, 500) || arg[0] == '-') { kh_buf_free(&cfg); *result = kt_result(0, "", "delete needs a directory URL ending in \"/\" and a file name"); return; }
        char q[560]; snprintf(q, sizeof q, "%s %s", is_sftp ? "rm" : "DELE", arg);
        ok = kt_cfg_str(&cfg, "quote", q) && kh_buf_str(&cfg, "list-only\n");
    } else { kh_buf_free(&cfg); *result = kt_result(0, "", "unknown operation"); return; }
    if (!ok) { kh_buf_free(&cfg); *result = kt_result(0, "", "out of memory"); return; }

    int ran = kt_run(&cfg, timeout_s, (size_t)max_bytes, &out, err, sizeof err);
    memset(cfg.p, 0, cfg.len);                                         // the config held the password
    kh_buf_free(&cfg);
    if (partname[0]) {
        if (ran) {
#ifdef _WIN32
            if (!MoveFileExA(partname, arg, MOVEFILE_REPLACE_EXISTING)) { remove(partname); ran = 0; kh_set_err(err, sizeof err, "could not move the downloaded file into place"); }
#else
            if (rename(partname, arg) != 0) { remove(partname); ran = 0; kh_set_err(err, sizeof err, "could not move the downloaded file into place"); }
#endif
        } else remove(partname);
    }
    *result = ran ? kt_result(1, strcmp(op, "list") == 0 ? (out.p ? out.p : "") : "", "") : kt_result(0, "", err);
    kh_buf_free(&out);
}

void fn_curl_smtp(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    char err[300] = "";
    if (argc != 7 || args[0].type != VAL_STRING || args[3].type != VAL_STRING || args[4].type != VAL_ARRAY || args[5].type != VAL_STRING) { *result = kt_result(0, "", "bad arguments"); return; }
    for (int i = 1; i <= 2; i++) if (args[i].type != VAL_NIL && args[i].type != VAL_STRING) { *result = kt_result(0, "", "bad arguments"); return; }
    const char *url = args[0].as.string;
    const char *user = args[1].type == VAL_STRING ? args[1].as.string : NULL;
    const char *pass = args[2].type == VAL_STRING ? args[2].as.string : NULL;
    const char *from = args[3].as.string, *msg = args[5].as.string;
    Value opts = args[6];
    static const char *schemes[] = { "smtps", "smtp", NULL };
    int sl = kt_url_scheme(url, schemes, err, sizeof err);
    if (!sl) { *result = kt_result(0, "", err); return; }
    int implicit_tls = (sl == 5);
    int timeout_s, connect_s;
    if (!kt_opt_int(opts, "timeout_s", 60, 1, 3600, &timeout_s) || !kt_opt_int(opts, "connect_s", 10, 1, 120, &connect_s)) { *result = kt_result(0, "", "bad option value"); return; }
    int allow_plain = kt_opt_bool(opts, "allow_plaintext");
    const char *ca = NULL;
    Value *cav = kt_opt(opts, "ca_cert");
    if (cav && cav->type == VAL_STRING) { if (!kt_clean(cav->as.string, 1000)) { *result = kt_result(0, "", "bad ca_cert path"); return; } ca = cav->as.string; }
    if (user && (!kt_clean(user, 256) || strchr(user, ':'))) { *result = kt_result(0, "", "invalid user name"); return; }
    if (pass && pass[0] && !kt_clean(pass, 256)) { *result = kt_result(0, "", "invalid password"); return; }
    if (!kt_valid_mailbox(from)) { *result = kt_result(0, "", "invalid sender address"); return; }
    int nr = AS_ARRAY_COUNT(args[4]);
    if (nr < 1 || nr > 100) { *result = kt_result(0, "", "give between 1 and 100 recipients"); return; }
    for (int i = 0; i < nr; i++) {
        Value r = AS_ARRAY_ITEMS(args[4])[i];
        if (r.type != VAL_STRING || !kt_valid_mailbox(r.as.string)) { *result = kt_result(0, "", "invalid recipient address"); return; }
    }
    size_t mlen = strlen(msg);
    if (mlen == 0 || mlen > 25u * 1024u * 1024u) { *result = kt_result(0, "", "the message is empty or larger than 25 MB"); return; }

    // the message goes through a private temp file (0600) that we create and delete
    char tmpname[600] = "";
#ifdef _WIN32
    { char dir[MAX_PATH]; GetTempPathA(MAX_PATH, dir); if (!GetTempFileNameA(dir, "ksm", 0, tmpname)) { *result = kt_result(0, "", "could not create a temporary file"); return; } }
    FILE *tf = fopen(tmpname, "wb");
    if (!tf) { *result = kt_result(0, "", "could not create a temporary file"); return; }
    size_t wrote = fwrite(msg, 1, mlen, tf); fclose(tf);
#else
    { const char *td = getenv("TMPDIR"); if (!td || !*td) td = "/tmp"; snprintf(tmpname, sizeof tmpname, "%s/kosh_mail_XXXXXX", td); }
    int tfd = mkstemp(tmpname);
    if (tfd < 0) { *result = kt_result(0, "", "could not create a temporary file"); return; }
    size_t wrote = 0;
    while (wrote < mlen) { ssize_t n = write(tfd, msg + wrote, mlen - wrote); if (n <= 0) break; wrote += (size_t)n; }
    close(tfd);
#endif
    if (wrote != mlen) { remove(tmpname); *result = kt_result(0, "", "could not write the message to a temporary file"); return; }

    kh_buf cfg = { NULL, 0, 0 }, out = { NULL, 0, 0 };
    char scheme_eq[16]; snprintf(scheme_eq, sizeof scheme_eq, "=%.*s", sl, url);
    for (char *q = scheme_eq; *q; q++) *q = (char)tolower((unsigned char)*q);
    int ok = kt_cfg_str(&cfg, "url", url)
          && kt_common_cfg(&cfg, scheme_eq, user, pass, connect_s, timeout_s, 1, ca)
          && kt_cfg_str(&cfg, "mail-from", from)
          && kt_cfg_str(&cfg, "upload-file", tmpname);
    /* (no curl "crlf" option: the message is built with CRLF already, and curl's option would turn
     *  every CRLF into CR CR LF and break all the headers - found by the aiosmtpd integration test) */
    if (ok && !implicit_tls && !allow_plain) ok = kh_buf_str(&cfg, "ssl-reqd\n");
    for (int i = 0; ok && i < nr; i++) ok = kt_cfg_str(&cfg, "mail-rcpt", AS_ARRAY_ITEMS(args[4])[i].as.string);
    if (!ok) { kh_buf_free(&cfg); remove(tmpname); *result = kt_result(0, "", "out of memory"); return; }
    int ran = kt_run(&cfg, timeout_s, 1024 * 1024, &out, err, sizeof err);
    memset(cfg.p, 0, cfg.len);
    kh_buf_free(&cfg); kh_buf_free(&out);
    remove(tmpname);
    *result = ran ? kt_result(1, "", "") : kt_result(0, "", err);
}


// ===========================================================================
// _ssh_exec(host, port, user, identity, command, opts)  -> {"ok","exit_code","stdout","stderr","error"}
//
// Runs `command` on a remote machine through the system OpenSSH client (ssh / ssh.exe, which must be
// installed). ssh is started with an argument VECTOR (no local shell), so host / user / identity can
// never be turned into extra ssh options: they are validated and the host cannot start with "-".
// Options forced on every call: BatchMode (never prompts: key authentication only, password login is
// off), StrictHostKeyChecking=yes (an unknown or CHANGED host key is refused; opts.accept_new = true
// switches to "accept-new", trust-on-first-use), no agent / X11 / port forwarding, -F none (your
// ~/.ssh/config is NOT read unless opts.use_ssh_config), connect + total timeouts, a 4 MB output cap.
// The remote COMMAND is interpreted by the remote shell: the caller must quote untrusted parts
// (packages/ssh_client has ssh_exec_args which quotes every argument for you).
//   opts: timeout_s (1-3600, default 60), connect_s (1-120, 10), accept_new, known_hosts (file),
//         use_ssh_config, max_bytes (default 4194304), stdin (text sent to the command)
// ===========================================================================
static int kt_name_ok(const char *s, size_t maxlen, const char *extra) {
    size_t n = s ? strlen(s) : 0;
    if (n == 0 || n > maxlen || s[0] == '-') return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || strchr(extra, c))) return 0;
    }
    return 1;
}

void fn_ssh_exec(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    char err[300] = "";
    Value m = value_map_empty();
    *result = m;
    #define SSH_FAIL(msg) do { Value r = value_map_empty(); map_set(&r, "ok", value_bool(0)); map_set(&r, "exit_code", value_number(-1)); \
        map_set(&r, "stdout", value_string("")); map_set(&r, "stderr", value_string("")); map_set(&r, "error", value_string(msg)); *result = r; return; } while (0)
    if (argc != 6 || args[0].type != VAL_STRING || args[1].type != VAL_NUMBER || args[2].type != VAL_STRING ||
        (args[3].type != VAL_NIL && args[3].type != VAL_STRING) || args[4].type != VAL_STRING) SSH_FAIL("bad arguments");
    const char *host = args[0].as.string, *user = args[2].as.string, *ident = args[3].type == VAL_STRING ? args[3].as.string : NULL;
    const char *cmd = args[4].as.string;
    Value opts = args[5];
    double portd = args[1].as.number;
    if (portd != (double)(long)portd || portd < 1 || portd > 65535) SSH_FAIL("port must be a whole number from 1 to 65535");
    if (!kt_name_ok(host, 253, ".-:_")) SSH_FAIL("invalid host name");
    if (!kt_name_ok(user, 64, "._-")) SSH_FAIL("invalid user name");
    if (ident && !kt_clean(ident, 1000)) SSH_FAIL("invalid identity file path");
    size_t cl = strlen(cmd);
    if (cl == 0 || cl > 100000) SSH_FAIL("the command is empty or longer than 100000 bytes");
    int timeout_s, connect_s, max_bytes;
    if (!kt_opt_int(opts, "timeout_s", 60, 1, 3600, &timeout_s) || !kt_opt_int(opts, "connect_s", 10, 1, 120, &connect_s) ||
        !kt_opt_int(opts, "max_bytes", 4194304, 1, 1 << 28, &max_bytes)) SSH_FAIL("bad option value");
    const char *kh = NULL;
    Value *khv = kt_opt(opts, "known_hosts");
    if (khv && khv->type == VAL_STRING) { if (!kt_clean(khv->as.string, 1000)) SSH_FAIL("invalid known_hosts path"); kh = khv->as.string; }
    const char *stdin_data = ""; size_t stdin_len = 0;
    Value *sv = kt_opt(opts, "stdin");
    if (sv && sv->type == VAL_STRING) { stdin_data = sv->as.string; stdin_len = strlen(stdin_data); if (stdin_len > 4u * 1024u * 1024u) SSH_FAIL("stdin is larger than 4 MB"); }

    char o_conn[48], o_strict[48], o_kh[1100], port[16], o_cfg[16];
    snprintf(o_conn, sizeof o_conn, "ConnectTimeout=%d", connect_s);
    snprintf(o_strict, sizeof o_strict, "StrictHostKeyChecking=%s", kt_opt_bool(opts, "accept_new") ? "accept-new" : "yes");
    snprintf(port, sizeof port, "%d", (int)portd);
    char *av[48]; int n = 0;
#ifdef _WIN32
    av[n++] = (char *)"ssh.exe";
    snprintf(o_cfg, sizeof o_cfg, "NUL");
#else
    av[n++] = (char *)"ssh";
    snprintf(o_cfg, sizeof o_cfg, "/dev/null");
#endif
    av[n++] = (char *)"-T";
    if (!kt_opt_bool(opts, "use_ssh_config")) { av[n++] = (char *)"-F"; av[n++] = o_cfg; }
    const char *fixed[] = { "BatchMode=yes", "PasswordAuthentication=no", "KbdInteractiveAuthentication=no", "ForwardAgent=no",
                            "ForwardX11=no", "ClearAllForwardings=yes", "PermitLocalCommand=no", "ServerAliveInterval=5",
                            "ServerAliveCountMax=3", NULL };
    for (int i = 0; fixed[i]; i++) { av[n++] = (char *)"-o"; av[n++] = (char *)fixed[i]; }
    av[n++] = (char *)"-o"; av[n++] = o_conn;
    av[n++] = (char *)"-o"; av[n++] = o_strict;
    if (kh) { snprintf(o_kh, sizeof o_kh, "UserKnownHostsFile=%s", kh); av[n++] = (char *)"-o"; av[n++] = o_kh; }
    if (ident) { av[n++] = (char *)"-o"; av[n++] = (char *)"IdentitiesOnly=yes"; av[n++] = (char *)"-i"; av[n++] = (char *)ident; }
    av[n++] = (char *)"-p"; av[n++] = port;
    av[n++] = (char *)"-l"; av[n++] = (char *)user;
    av[n++] = (char *)host;
    av[n++] = (char *)cmd;
    av[n] = NULL;

    kh_buf out = { NULL, 0, 0 }, errb = { NULL, 0, 0 };
    int code = -1;
    int ran = kt_spawn(av, stdin_data, stdin_len, timeout_s, (size_t)max_bytes, &out, &errb, &code, err, sizeof err);
    Value r = value_map_empty();
    if (!ran) {
        if (strstr(err, "was not found")) snprintf(err, sizeof err, "the ssh program was not found: install the OpenSSH client");
        map_set(&r, "ok", value_bool(0)); map_set(&r, "exit_code", value_number(-1));
        map_set(&r, "stdout", value_string("")); map_set(&r, "stderr", value_string("")); map_set(&r, "error", value_string(err));
    } else {
        char errtxt[300] = "";
        if (code == 255 && errb.p && errb.len) {            // 255 = ssh itself failed (not the remote command)
            size_t l = 0;
            while (l < errb.len && errb.p[l] != '\n' && l < sizeof errtxt - 1) l++;
            memcpy(errtxt, errb.p, l); errtxt[l] = '\0';
        }
        kh_buf_add(&out, "", 1);                              // NUL-terminate for value_string
        if (errb.p) kh_buf_add(&errb, "", 1);
        map_set(&r, "ok", value_bool(code == 0));
        map_set(&r, "exit_code", value_number(code));
        map_set(&r, "stdout", value_string(out.p ? out.p : ""));
        map_set(&r, "stderr", value_string(errb.p ? errb.p : ""));
        map_set(&r, "error", value_string(errtxt));
    }
    kh_buf_free(&out); kh_buf_free(&errb);
    *result = r;
    #undef SSH_FAIL
}

// ===========================================================================
// exec(argv [, opts])  - run a program WITHOUT a shell
//   argv  : array of strings; argv[0] is looked up on PATH ("ffmpeg", ["ffmpeg", "-i", ...])
//   opts  : { timeout_s (default 600), max_bytes (default 16 MB of stdout), stdin }
//   result: { ok, code, stdout, stderr, error }   (stderr keeps only its first 2 KB)
// Every argument goes straight to execvp()/CreateProcess, so nothing is parsed by a shell and
// file names with spaces or quotes are safe.
// ===========================================================================
void fn_exec(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    #define EXEC_FAIL(msg) do { Value r = value_map_empty(); map_set(&r, "ok", value_bool(0)); map_set(&r, "code", value_number(-1)); \
        map_set(&r, "stdout", value_string("")); map_set(&r, "stderr", value_string("")); map_set(&r, "error", value_string(msg)); *result = r; return; } while (0)
    if (argc < 1 || argc > 2 || args[0].type != VAL_ARRAY) EXEC_FAIL("exec(argv [, options]) needs an array of strings");
    int n = AS_ARRAY_COUNT(args[0]);
    if (n < 1 || n > 512) EXEC_FAIL("argv must hold between 1 and 512 strings");
    char *av[514];
    for (int i = 0; i < n; i++) {
        Value it = AS_ARRAY_ITEMS(args[0])[i];
        if (it.type != VAL_STRING) EXEC_FAIL("every element of argv must be a string");
        av[i] = (char *)it.as.string;
    }
    av[n] = NULL;
    if (av[0][0] == '\0') EXEC_FAIL("the program name is empty");
    Value opts = argc == 2 ? args[1] : value_nil();
    int timeout_s, max_bytes;
    if (!kt_opt_int(opts, "timeout_s", 600, 1, 86400, &timeout_s) ||
        !kt_opt_int(opts, "max_bytes", 16 * 1024 * 1024, 1, 1 << 30, &max_bytes)) EXEC_FAIL("bad option value");
    const char *stdin_data = ""; size_t stdin_len = 0;
    Value *sv = kt_opt(opts, "stdin");
    if (sv && sv->type == VAL_STRING) { stdin_data = sv->as.string; stdin_len = strlen(stdin_data); }

    kh_buf out = { NULL, 0, 0 }, errb = { NULL, 0, 0 };
    char err[300] = ""; int code = -1;
    kt_grace_s = 0;
    int ran = kt_spawn(av, stdin_data, stdin_len, timeout_s, (size_t)max_bytes, &out, &errb, &code, err, sizeof err);
    kt_grace_s = 5;
    Value r = value_map_empty();
    if (!ran) {
        map_set(&r, "ok", value_bool(0)); map_set(&r, "code", value_number(-1));
        map_set(&r, "stdout", value_string("")); map_set(&r, "stderr", value_string(""));
        map_set(&r, "error", value_string(err));
    } else {
        kh_buf_add(&out, "", 1);
        kh_buf_add(&errb, "", 1);
        map_set(&r, "ok", value_bool(code == 0));
        map_set(&r, "code", value_number(code));
        map_set(&r, "stdout", value_string(out.p ? out.p : ""));
        map_set(&r, "stderr", value_string(errb.p ? errb.p : ""));
        map_set(&r, "error", value_string(""));
    }
    kh_buf_free(&out); kh_buf_free(&errb);
    *result = r;
    #undef EXEC_FAIL
}

// ===========================================================================
// http_download(url, path [, opts])  - save the response body (binary safe) to a file
//   opts: { method ("GET"), headers (map), body (string), timeout_s (120), max_bytes (256 MB) }
//   result: { ok, status, bytes, path, error }
// Written to path + ".part" first and renamed on success, so a failed download never leaves a
// half file at `path`. Up to 5 redirects are followed (http/https only).
// ===========================================================================
void fn_http_download(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    #define DL_FAIL(msg) do { Value r = value_map_empty(); map_set(&r, "ok", value_bool(0)); map_set(&r, "status", value_number(0)); \
        map_set(&r, "bytes", value_number(0)); map_set(&r, "path", value_string("")); map_set(&r, "error", value_string(msg)); *result = r; goto dl_done; } while (0)
    kh_buf cfg = { NULL, 0, 0 }, out = { NULL, 0, 0 };
    kh_hdrs hdrs = { NULL, 0 };
    char err[300] = "", tmp[1100] = "";
    *result = value_nil();
    if (argc < 2 || argc > 3 || args[0].type != VAL_STRING || args[1].type != VAL_STRING) DL_FAIL("http_download(url, path [, options]) needs two strings");
    const char *url = args[0].as.string, *path = args[1].as.string;
    Value opts = argc == 3 ? args[2] : value_nil();
    if (!kh_valid_url(url, err, sizeof err)) DL_FAIL(err);
    if (!kt_clean(path, 1000) || path[0] == '\0') DL_FAIL("invalid output path");
    int timeout_s, max_bytes;
    if (!kt_opt_int(opts, "timeout_s", 120, 1, 3600, &timeout_s) ||
        !kt_opt_int(opts, "max_bytes", 256 * 1024 * 1024, 1, 1 << 30, &max_bytes)) DL_FAIL("bad option value");
    const char *method = "GET";
    Value *mv = kt_opt(opts, "method");
    if (mv && mv->type == VAL_STRING) method = mv->as.string;
    if (!kh_valid_method(method)) DL_FAIL("invalid HTTP method");
    const char *body = NULL;
    Value *bv = kt_opt(opts, "body");
    if (bv && bv->type == VAL_STRING) body = bv->as.string;
    if (body && strlen(body) > KH_HTTP_INLINE_BODY) DL_FAIL("request body is larger than 64 KB (http_download)");
    Value *hv = kt_opt(opts, "headers");
    if (hv && !kh_hdrs_from_map(&hdrs, *hv, err, sizeof err)) DL_FAIL(err);
    if (body && !kh_hdrs_has(&hdrs, "content-type") && !kh_hdrs_add(&hdrs, "Content-Type: application/json", err, sizeof err)) DL_FAIL(err);
    snprintf(tmp, sizeof tmp, "%s.part", path);

    int ok = kt_cfg_str(&cfg, "url", url) && kt_cfg_str(&cfg, "request", method);
    if (body) ok = ok && kt_cfg_str(&cfg, "data-raw", body);
    for (int i = 0; ok && i < hdrs.n; i++) ok = kt_cfg_str(&cfg, "header", hdrs.v[i]);
    char num[96];
    snprintf(num, sizeof num, "connect-timeout = %d\nmax-time = %d\nmax-filesize = %d\nmax-redirs = 5\n", g_http.connect_s, timeout_s, max_bytes);
    ok = ok && kt_cfg_str(&cfg, "output", tmp) && kt_cfg_str(&cfg, "proto", "=http,https") && kt_cfg_str(&cfg, "proto-redir", "=http,https")
            && kt_cfg_str(&cfg, "write-out", "%{http_code}") && kh_buf_str(&cfg, num)
            && kh_buf_str(&cfg, "location\ntlsv1.2\nsilent\nshow-error\ngloboff\n");
    if (!ok) DL_FAIL("out of memory");

    int ran = kt_run(&cfg, timeout_s, 64, &out, err, sizeof err);
    long status = 0;
    if (out.p) { const char *d = out.p; while (*d >= '0' && *d <= '9' && status < 100000) { status = status * 10 + (*d - '0'); d++; } }
    if (!ran) { remove(tmp); DL_FAIL(err[0] ? err : "download failed"); }
    if (status < 200 || status >= 300) { remove(tmp); snprintf(err, sizeof err, "HTTP status %ld", status);
        Value r = value_map_empty(); map_set(&r, "ok", value_bool(0)); map_set(&r, "status", value_number((double)status));
        map_set(&r, "bytes", value_number(0)); map_set(&r, "path", value_string("")); map_set(&r, "error", value_string(err)); *result = r; goto dl_done; }
    FILE *f = fopen(tmp, "rb");
    long size = 0;
    if (f) { fseek(f, 0, SEEK_END); size = ftell(f); fclose(f); } else DL_FAIL("the download produced no file");
#ifdef _WIN32
    remove(path);
#endif
    if (rename(tmp, path) != 0) { remove(tmp); DL_FAIL("could not move the finished download into place"); }
    { Value r = value_map_empty(); map_set(&r, "ok", value_bool(1)); map_set(&r, "status", value_number((double)status));
      map_set(&r, "bytes", value_number((double)size)); map_set(&r, "path", value_string(path)); map_set(&r, "error", value_string("")); *result = r; }
dl_done:
    kh_buf_free(&cfg); kh_buf_free(&out); kh_hdrs_free(&hdrs);
    #undef DL_FAIL
}

void requests_register_all(Environment *env) {
    env_define(env, "http_get",       value_native("http_get",       fn_http_get));
    env_define(env, "http_post",      value_native("http_post",      fn_http_post));
    env_define(env, "http_post_json", value_native("http_post_json", fn_http_post_json));
    env_define(env, "http_put",       value_native("http_put",       fn_http_put));
    env_define(env, "http_delete",    value_native("http_delete",    fn_http_delete));
    env_define(env, "http_request",   value_native("http_request",   fn_http_request));
    env_define(env, "http_configure", value_native("http_configure", fn_http_configure));
    env_define(env, "url_encode",     value_native("url_encode",     fn_url_encode));
    env_define(env, "url_decode",     value_native("url_decode",     fn_url_decode));
    env_define(env, "_curl_ftp",      value_native("_curl_ftp",      fn_curl_ftp));
    env_define(env, "_curl_smtp",     value_native("_curl_smtp",     fn_curl_smtp));
    env_define(env, "_ssh_exec",      value_native("_ssh_exec",      fn_ssh_exec));
    env_define(env, "exec",           value_native("exec",           fn_exec));
    env_define(env, "http_download",  value_native("http_download",  fn_http_download));
}