/* See webi_ws.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include <stdint.h>
#ifndef _WIN32
#include <strings.h>
#endif
#include "webi_ws.h"

#ifdef _WIN32
  #include <ws2tcpip.h>
  #include <windows.h>
  #define ws_close_sock closesocket
  static void ws_nonblock(ws_sock_t s) { u_long m = 1; ioctlsocket(s, FIONBIO, &m); }
  static int ws_would_block(void) { int e = WSAGetLastError(); return e == WSAEWOULDBLOCK || e == WSAEINTR; }
  #define ws_poll(f, n, t) WSAPoll((f), (ULONG)(n), (t))
#else
  #include <unistd.h>
  #include <fcntl.h>
  #include <poll.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #define ws_close_sock close
  static void ws_nonblock(ws_sock_t s) { int f = fcntl(s, F_GETFL, 0); fcntl(s, F_SETFL, f | O_NONBLOCK); }
  static int ws_would_block(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
  #define ws_poll(f, n, t) poll((f), (nfds_t)(n), (t))
#endif

/* ------------------------------------------------------------------------- limits (ws_configure) */
#define WS_HARD_MAX_CONNS 1024
static int g_max_conns      = 256;
static size_t g_max_message = 1024 * 1024;       /* a whole (reassembled) message */
static size_t g_max_outbuf  = 4 * 1024 * 1024;   /* queued bytes for one slow client before it is cut off */
static int g_ping_s         = 30;                /* ping after this much silence */
static int g_idle_s         = 90;                /* close when a ping stays unanswered this long */

typedef struct {
    int used;
    unsigned long id;
    ws_sock_t fd;
    char ip[64], route[256];
    unsigned char *rbuf; size_t rlen, rcap;
    unsigned char *obuf; size_t olen, ooff;
    unsigned char *msg; size_t mlen; int msg_op;
    unsigned long long last_rx, ping_sent;
    int awaiting_pong;
    int closing;                    /* we sent a close frame (or decided to) and wait for the peer / the flush */
    unsigned long long close_deadline;
    int close_code; int doomed;     /* doomed: drop as soon as the output is flushed */
} Ws;
static Ws g_ws[WS_HARD_MAX_CONNS];
static int g_ws_n = 0;
static unsigned long g_next_id = 1;
static VM *g_vm = NULL;

void ws_set_vm(void *vm) { g_vm = (VM *)vm; }
int ws_count(void) { return g_ws_n; }

static unsigned long long now_ms(void) {
#ifdef _WIN32
    return (unsigned long long)GetTickCount64();
#else
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000ULL + (unsigned long long)(t.tv_nsec / 1000000L);
#endif
}

/* ------------------------------------------------------------------------- SHA-1 + base64 (handshake only) */
typedef struct { uint32_t h[5]; uint64_t len; unsigned char buf[64]; size_t n; } Sha1;
#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
static void sha1_block(Sha1 *c, const unsigned char *p) {
    uint32_t w[80], a, b, cc, d, e, f, k, t;
    for (int i = 0; i < 16; i++) w[i] = ((uint32_t)p[4*i] << 24) | ((uint32_t)p[4*i+1] << 16) | ((uint32_t)p[4*i+2] << 8) | p[4*i+3];
    for (int i = 16; i < 80; i++) w[i] = ROL(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    a = c->h[0]; b = c->h[1]; cc = c->h[2]; d = c->h[3]; e = c->h[4];
    for (int i = 0; i < 80; i++) {
        if (i < 20) { f = (b & cc) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ cc ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & cc) | (b & d) | (cc & d); k = 0x8F1BBCDC; }
        else { f = b ^ cc ^ d; k = 0xCA62C1D6; }
        t = ROL(a, 5) + f + e + k + w[i]; e = d; d = cc; cc = ROL(b, 30); b = a; a = t;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e;
}
static void sha1_init(Sha1 *c) { c->h[0] = 0x67452301; c->h[1] = 0xEFCDAB89; c->h[2] = 0x98BADCFE; c->h[3] = 0x10325476; c->h[4] = 0xC3D2E1F0; c->len = 0; c->n = 0; }
static void sha1_update(Sha1 *c, const unsigned char *d, size_t len) {
    c->len += len;
    while (len) {
        size_t take = 64 - c->n; if (take > len) take = len;
        memcpy(c->buf + c->n, d, take); c->n += take; d += take; len -= take;
        if (c->n == 64) { sha1_block(c, c->buf); c->n = 0; }
    }
}
static void sha1_final(Sha1 *c, unsigned char out[20]) {
    uint64_t bits = c->len * 8; unsigned char pad = 0x80, zero = 0;
    sha1_update(c, &pad, 1);
    while (c->n != 56) sha1_update(c, &zero, 1);
    unsigned char lb[8]; for (int i = 0; i < 8; i++) lb[i] = (unsigned char)(bits >> (56 - 8 * i));
    sha1_update(c, lb, 8);
    for (int i = 0; i < 5; i++) { out[4*i] = (unsigned char)(c->h[i] >> 24); out[4*i+1] = (unsigned char)(c->h[i] >> 16); out[4*i+2] = (unsigned char)(c->h[i] >> 8); out[4*i+3] = (unsigned char)c->h[i]; }
}
static void b64(const unsigned char *in, size_t n, char *out) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = (unsigned)in[i] << 16; if (i + 1 < n) v |= (unsigned)in[i+1] << 8; if (i + 2 < n) v |= in[i+2];
        out[o++] = T[(v >> 18) & 63]; out[o++] = T[(v >> 12) & 63];
        out[o++] = (i + 1 < n) ? T[(v >> 6) & 63] : '='; out[o++] = (i + 2 < n) ? T[v & 63] : '=';
    }
    out[o] = 0;
}
/* a Sec-WebSocket-Key is the base64 of exactly 16 bytes: 24 characters, "==" at the end */
static int valid_key(const char *k) {
    if (strlen(k) != 24 || k[22] != '=' || k[23] != '=') return 0;
    for (int i = 0; i < 22; i++) if (!(isalnum((unsigned char)k[i]) || k[i] == '+' || k[i] == '/')) return 0;
    return 1;
}

/* ------------------------------------------------------------------------- UTF-8 (strict, RFC 3629) */
static int utf8_ok(const unsigned char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned char c = s[i];
        if (c < 0x80) { i++; continue; }
        int len; uint32_t cp, min;
        if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; min = 0x800; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; min = 0x10000; }
        else return 0;
        if (i + (size_t)len > n) return 0;
        for (int j = 1; j < len; j++) { if ((s[i+j] & 0xC0) != 0x80) return 0; cp = (cp << 6) | (s[i+j] & 0x3F); }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
        i += (size_t)len;
    }
    return 1;
}

/* ------------------------------------------------------------------------- header parsing */
/* finds header `name` in "A: b\r\nC: d\r\n..."; returns 0 absent, 1 once (value copied), 2 repeated */
static int find_header(const char *h, const char *name, char *out, size_t outsz) {
    size_t nl = strlen(name); int found = 0;
    const char *p = h;
    while (p && *p) {
        const char *e = strchr(p, '\n'); size_t ll = e ? (size_t)(e - p) : strlen(p);
        if (ll > nl && strncasecmp(p, name, nl) == 0 && p[nl] == ':') {
            found++;
            if (found == 1) {
                const char *v = p + nl + 1; size_t vl = ll - nl - 1;
                while (vl && (*v == ' ' || *v == '\t')) { v++; vl--; }
                while (vl && (v[vl-1] == '\r' || v[vl-1] == ' ' || v[vl-1] == '\t')) vl--;
                if (vl >= outsz) vl = outsz - 1;
                memcpy(out, v, vl); out[vl] = 0;
            }
        }
        p = e ? e + 1 : NULL;
    }
    return found > 1 ? 2 : found;
}
/* does the comma-separated header value contain `token` (case-insensitive)? */
static int has_token(const char *v, const char *token) {
    size_t tl = strlen(token); const char *p = v;
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == '\t') p++;
        const char *s = p;
        while (*p && *p != ',') p++;
        size_t l = (size_t)(p - s);
        while (l && (s[l-1] == ' ' || s[l-1] == '\t')) l--;
        if (l == tl && strncasecmp(s, token, tl) == 0) return 1;
    }
    return 0;
}

static void send_blocking(ws_sock_t fd, const char *b, size_t n) {
    size_t off = 0;
    while (off < n) {
#ifdef MSG_NOSIGNAL
        long r = (long)send(fd, b + off, (int)(n - off), MSG_NOSIGNAL);
#else
        long r = (long)send(fd, b + off, (int)(n - off), 0);
#endif
        if (r <= 0) return;
        off += (size_t)r;
    }
}
static void http_error(ws_sock_t fd, int status, const char *reason, const char *extra) {
    char m[512];
    int n = snprintf(m, sizeof m, "HTTP/1.1 %d %s\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: %d\r\nConnection: close\r\n%s\r\n%s\n",
                     status, reason, (int)strlen(reason) + 1, extra ? extra : "", reason);
    if (n > 0) send_blocking(fd, m, (size_t)n);
}

/* ------------------------------------------------------------------------- connection plumbing */
static Ws *ws_by_id(unsigned long id) {
    for (int i = 0; i < WS_HARD_MAX_CONNS; i++) if (g_ws[i].used && g_ws[i].id == id) return &g_ws[i];
    return NULL;
}
static void ws_free(Ws *c) {
    if (!c->used) return;
    free(c->rbuf); free(c->obuf); free(c->msg);
    ws_close_sock(c->fd);
    memset(c, 0, sizeof *c);
    g_ws_n--;
}
static char *hex_of(const unsigned char *d, size_t n) {
    char *h = malloc(n * 2 + 1); if (!h) return NULL;
    for (size_t i = 0; i < n; i++) snprintf(h + 2 * i, 3, "%02x", d[i]);
    h[n * 2] = 0; return h;
}
/* calls Kosh ws_dispatch(event). Returns 0 if the handler raised a runtime error (it is contained here). */
static int dispatch(Ws *c, const char *type, const unsigned char *data, size_t dlen, int binary, int code, const char *reason, int clean) {
    if (!g_vm) return 1;
    Value ev = value_map_empty();
    map_set(&ev, "type", value_string(type));
    map_set(&ev, "id", value_number((double)c->id));
    map_set(&ev, "path", value_string(c->route));
    map_set(&ev, "ip", value_string(c->ip));
    if (data) {
        char *t = malloc(dlen + 1); char *h = hex_of(data, dlen);
        if (t) { memcpy(t, data, dlen); t[dlen] = 0; map_set(&ev, "data", value_string(t)); free(t); }
        if (h) { map_set(&ev, "hex", value_string(h)); free(h); }
        map_set(&ev, "len", value_number((double)dlen));
        map_set(&ev, "binary", value_bool(binary));
    }
    if (code >= 0) { map_set(&ev, "code", value_number(code)); map_set(&ev, "reason", value_string(reason ? reason : "")); map_set(&ev, "clean", value_bool(clean)); }
    Value args[1] = { ev };
    Value r = vm_call_fn(g_vm, "ws_dispatch", 1, args);
    value_free(r);
    if (g_vm->had_runtime_error) {
        fprintf(stderr, "[webi_socket] the %s handler raised a runtime error on connection %lu; closing it\n", type, c->id);
        g_vm->had_runtime_error = 0;
        return 0;
    }
    return 1;
}

static int obuf_add(Ws *c, const unsigned char *d, size_t n) {
    if (c->olen - c->ooff + n > g_max_outbuf) return 0;
    if (c->ooff && c->ooff == c->olen) { c->olen = c->ooff = 0; }
    unsigned char *nb = realloc(c->obuf, c->olen + n);
    if (!nb) return 0;
    c->obuf = nb; memcpy(c->obuf + c->olen, d, n); c->olen += n; return 1;
}
static void flush(Ws *c) {
    while (c->ooff < c->olen) {
#ifdef MSG_NOSIGNAL
        long r = (long)send(c->fd, (const char *)c->obuf + c->ooff, (int)(c->olen - c->ooff), MSG_NOSIGNAL);
#else
        long r = (long)send(c->fd, (const char *)c->obuf + c->ooff, (int)(c->olen - c->ooff), 0);
#endif
        if (r > 0) { c->ooff += (size_t)r; continue; }
        if (r < 0 && ws_would_block()) return;
        c->doomed = 1; c->olen = c->ooff = 0; return;           /* connection broke */
    }
    c->olen = c->ooff = 0;
}
/* a server frame (never masked) */
static int send_frame(Ws *c, int opcode, const unsigned char *p, size_t n) {
    unsigned char h[10]; size_t hl = 0;
    h[hl++] = (unsigned char)(0x80 | opcode);
    if (n < 126) h[hl++] = (unsigned char)n;
    else if (n < 65536) { h[hl++] = 126; h[hl++] = (unsigned char)(n >> 8); h[hl++] = (unsigned char)n; }
    else { h[hl++] = 127; for (int i = 7; i >= 0; i--) h[hl++] = (unsigned char)((uint64_t)n >> (8 * i)); }
    if (!obuf_add(c, h, hl) || (n && !obuf_add(c, p, n))) {
        /* the client is not reading: cut it off instead of letting its backlog grow without bound */
        c->doomed = 1; c->olen = c->ooff = 0; return 0;
    }
    flush(c);
    return 1;
}
static void start_close(Ws *c, int code, const char *reason) {
    if (c->closing) return;
    unsigned char b[125]; size_t n = 0;
    if (code > 0) { b[n++] = (unsigned char)(code >> 8); b[n++] = (unsigned char)code; }
    if (reason && code > 0) { size_t rl = strlen(reason); if (rl > 123) rl = 123; memcpy(b + n, reason, rl); n += rl; }
    c->closing = 1; c->close_code = code; c->close_deadline = now_ms() + 5000;
    send_frame(c, 8, b, n);
}
static int valid_close_code(int c) { return (c >= 1000 && c <= 1003) || (c >= 1007 && c <= 1014) || (c >= 3000 && c <= 4999); }

static void fail(Ws *c, int code, const char *why) { start_close(c, code, why); c->doomed = 1; }   /* send close, then drop after the flush */

/* handles every complete frame in rbuf. Returns after the connection is closing/doomed. */
static void parse(Ws *c) {
    for (;;) {
        if (c->doomed) return;
        if (c->rlen < 2) return;
        unsigned char *b = c->rbuf;
        int fin = b[0] >> 7, rsv = (b[0] >> 4) & 7, op = b[0] & 15, masked = b[1] >> 7;
        uint64_t len = b[1] & 127; size_t hl = 2;
        if (rsv) { fail(c, 1002, "reserved bits set"); return; }
        if (!masked) { fail(c, 1002, "client frames must be masked"); return; }
        if (len == 126) { if (c->rlen < 4) return; len = ((uint64_t)b[2] << 8) | b[3]; hl = 4; }
        else if (len == 127) {
            if (c->rlen < 10) return;
            len = 0; for (int i = 0; i < 8; i++) len = (len << 8) | b[2 + i]; hl = 10;
            if (len >> 63) { fail(c, 1002, "bad frame length"); return; }
        }
        if (op >= 8) {
            if (!fin) { fail(c, 1002, "fragmented control frame"); return; }
            if (len > 125) { fail(c, 1002, "control frame too long"); return; }
        } else if (op > 2) { fail(c, 1002, "unknown opcode"); return; }
        if (len > g_max_message) { fail(c, 1009, "message too big"); return; }          /* never allocate for it */
        if (c->rlen < hl + 4 + len) return;
        unsigned char mask[4]; memcpy(mask, b + hl, 4);
        unsigned char *pl = b + hl + 4;
        for (size_t i = 0; i < (size_t)len; i++) pl[i] ^= mask[i & 3];
        size_t flen = hl + 4 + (size_t)len;

        if (op == 8) {                                                    /* close */
            int code = 1005; const char *reason = ""; char rb[124]; rb[0] = 0;
            if (len == 1) { fail(c, 1002, "bad close frame"); return; }
            if (len >= 2) {
                code = (pl[0] << 8) | pl[1];
                if (!valid_close_code(code)) { fail(c, 1002, "bad close code"); return; }
                if (len > 2) { if (!utf8_ok(pl + 2, (size_t)len - 2)) { fail(c, 1007, "close reason is not UTF-8"); return; } memcpy(rb, pl + 2, (size_t)len - 2); rb[len - 2] = 0; reason = rb; }
            }
            int was_closing = c->closing;
            if (!c->closing) start_close(c, code == 1005 ? 1000 : code, NULL);
            c->doomed = 1;
            if (!was_closing) { c->close_code = code; }
            /* tell the app (clean close) once */
            dispatch(c, "close", NULL, 0, 0, code, reason, 1);
            c->close_code = -2;                                          /* marks "close event already sent" */
            return;
        }
        if (op == 9) { send_frame(c, 10, pl, (size_t)len); }
        else if (op == 10) { c->awaiting_pong = 0; }
        else if (!c->closing) {
            int ok = 1;
            if (op == 0) { if (!c->msg_op) { fail(c, 1002, "unexpected continuation"); return; } }
            else { if (c->msg_op) { fail(c, 1002, "new message inside a fragmented one"); return; } c->msg_op = op; }
            if (c->mlen + (size_t)len > g_max_message) { fail(c, 1009, "message too big"); return; }
            if (len) {
                unsigned char *nm = realloc(c->msg, c->mlen + (size_t)len);
                if (!nm) { fail(c, 1011, "out of memory"); return; }
                c->msg = nm; memcpy(c->msg + c->mlen, pl, (size_t)len); c->mlen += (size_t)len;
            }
            if (fin) {
                int is_text = (c->msg_op == 1);
                if (is_text && !utf8_ok(c->msg, c->mlen)) { fail(c, 1007, "text is not valid UTF-8"); return; }
                unsigned char *m = c->msg; size_t ml = c->mlen;
                c->msg = NULL; c->mlen = 0; c->msg_op = 0;
                unsigned long id = c->id;
                ok = dispatch(c, "message", m ? m : (const unsigned char *)"", ml, !is_text, -1, NULL, 0);
                free(m);
                Ws *again = ws_by_id(id);                                 /* the handler may have closed it */
                if (!again) return;
                if (!ok) { fail(again, 1011, "internal error"); return; }
            }
        }
        memmove(c->rbuf, c->rbuf + flen, c->rlen - flen); c->rlen -= flen;
    }
}

/* ------------------------------------------------------------------------- handshake */
int ws_adopt(ws_sock_t fd, const char *headers, const char *path, const char *ip, const char *route) {
    char v[600];
    if (!g_vm) { http_error(fd, 501, "Not Implemented: WebSockets need the VM build", NULL); return 0; }
    if (g_ws_n >= g_max_conns || g_ws_n >= WS_HARD_MAX_CONNS) { http_error(fd, 503, "Service Unavailable: too many WebSocket connections", "Retry-After: 5\r\n"); return 0; }
    int r = find_header(headers, "Upgrade", v, sizeof v);
    if (r != 1 || !has_token(v, "websocket")) { http_error(fd, 400, "Bad Request: not a WebSocket upgrade", NULL); return 0; }
    r = find_header(headers, "Connection", v, sizeof v);
    if (r == 0 || !has_token(v, "upgrade")) { http_error(fd, 400, "Bad Request: Connection must include Upgrade", NULL); return 0; }
    r = find_header(headers, "Sec-WebSocket-Version", v, sizeof v);
    if (r != 1 || strcmp(v, "13") != 0) { http_error(fd, 426, "Upgrade Required: supported WebSocket version is 13", "Sec-WebSocket-Version: 13\r\n"); return 0; }
    char key[64];
    r = find_header(headers, "Sec-WebSocket-Key", key, sizeof key);
    if (r != 1 || !valid_key(key)) { http_error(fd, 400, "Bad Request: invalid Sec-WebSocket-Key", NULL); return 0; }

    Sha1 s; unsigned char dig[20]; char acc[40];
    sha1_init(&s);
    sha1_update(&s, (const unsigned char *)key, strlen(key));
    sha1_update(&s, (const unsigned char *)"258EAFA5-E914-47DA-95CA-C5AB0DC85B11", 36);
    sha1_final(&s, dig); b64(dig, 20, acc);
    char resp[256];
    int n = snprintf(resp, sizeof resp, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", acc);
    send_blocking(fd, resp, (size_t)n);

    Ws *c = NULL;
    for (int i = 0; i < WS_HARD_MAX_CONNS; i++) if (!g_ws[i].used) { c = &g_ws[i]; break; }
    if (!c) return 0;
    memset(c, 0, sizeof *c);
    c->used = 1; c->id = g_next_id++; c->fd = fd; g_ws_n++;
    snprintf(c->ip, sizeof c->ip, "%s", ip ? ip : ""); snprintf(c->route, sizeof c->route, "%s", route ? route : path);
    c->last_rx = now_ms();
    ws_nonblock(fd);
    unsigned long id = c->id;
    if (!dispatch(c, "open", NULL, 0, 0, -1, NULL, 0)) { Ws *a = ws_by_id(id); if (a) fail(a, 1011, "internal error"); }
    return 1;
}

/* ------------------------------------------------------------------------- event loop step */
int ws_wait(ws_sock_t listen_fd, int timeout_ms) {
    struct pollfd fds[WS_HARD_MAX_CONNS + 1];
    int idx[WS_HARD_MAX_CONNS + 1]; int nf = 0;
    fds[nf].fd = listen_fd; fds[nf].events = POLLIN; fds[nf].revents = 0; idx[nf] = -1; nf++;
    for (int i = 0; i < WS_HARD_MAX_CONNS; i++) {
        if (!g_ws[i].used) continue;
        fds[nf].fd = g_ws[i].fd; fds[nf].events = POLLIN | (g_ws[i].olen > g_ws[i].ooff ? POLLOUT : 0); fds[nf].revents = 0; idx[nf] = i; nf++;
    }
    int pr = ws_poll(fds, nf, timeout_ms);
    int listener_ready = 0;
    if (pr > 0) {
        if (fds[0].revents & POLLIN) listener_ready = 1;
        for (int k = 1; k < nf; k++) {
            Ws *c = &g_ws[idx[k]];
            if (!c->used) continue;
            if (fds[k].revents & POLLOUT) flush(c);
            if (fds[k].revents & (POLLIN | POLLHUP | POLLERR)) {
                if (c->rcap - c->rlen < 4096) {
                    size_t nc = c->rcap ? c->rcap * 2 : 8192;
                    if (nc > g_max_message + 65536) nc = g_max_message + 65536;
                    if (nc > c->rcap) { unsigned char *nb = realloc(c->rbuf, nc); if (nb) { c->rbuf = nb; c->rcap = nc; } }
                }
                if (c->rcap > c->rlen) {
                    long n = (long)recv(c->fd, (char *)c->rbuf + c->rlen, (int)(c->rcap - c->rlen), 0);
                    if (n > 0) { c->rlen += (size_t)n; c->last_rx = now_ms(); c->awaiting_pong = 0; parse(c); }
                    else if (n == 0 || !ws_would_block()) c->doomed = 1;
                }
            }
        }
    }
    /* timers, and removal of finished connections */
    unsigned long long now = now_ms();
    for (int i = 0; i < WS_HARD_MAX_CONNS; i++) {
        Ws *c = &g_ws[i];
        if (!c->used) continue;
        if (!c->doomed && !c->closing) {
            if (c->awaiting_pong && now - c->ping_sent > (unsigned long long)g_idle_s * 1000ULL) { c->doomed = 1; c->olen = c->ooff = 0; }
            else if (!c->awaiting_pong && now - c->last_rx > (unsigned long long)g_ping_s * 1000ULL) { c->awaiting_pong = 1; c->ping_sent = now; send_frame(c, 9, (const unsigned char *)"", 0); }
        }
        if (c->closing && !c->doomed && now > c->close_deadline) c->doomed = 1;
        if (c->doomed && (c->ooff >= c->olen || now > c->close_deadline + 1000 || !c->closing)) {
            if (c->olen > c->ooff) flush(c);
            if (c->close_code != -2) dispatch(c, "close", NULL, 0, 0, c->closing ? (c->close_code > 0 ? c->close_code : 1006) : 1006, "", 0);
            ws_free(c);
        }
    }
    return listener_ready;
}

/* ------------------------------------------------------------------------- natives for Kosh */
void fn_ws_send(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    /* _ws_send(id, text, hex_or_nil): text frame, or a binary frame when hex is given */
    *result = value_bool(0);
    if (argc != 3 || args[0].type != VAL_NUMBER || args[1].type != VAL_STRING || (args[2].type != VAL_NIL && args[2].type != VAL_STRING)) return;
    Ws *c = ws_by_id((unsigned long)args[0].as.number);
    if (!c || c->closing || c->doomed) return;
    if (args[2].type == VAL_STRING) {
        const char *h = args[2].as.string; size_t hl = strlen(h);
        if (hl % 2 || hl / 2 > g_max_message) return;
        unsigned char *b = malloc(hl / 2 + 1); if (!b) return;
        for (size_t i = 0; i < hl / 2; i++) {
            int a = isxdigit((unsigned char)h[2*i]) ? (isdigit((unsigned char)h[2*i]) ? h[2*i] - '0' : (tolower(h[2*i]) - 'a' + 10)) : -1;
            int d = isxdigit((unsigned char)h[2*i+1]) ? (isdigit((unsigned char)h[2*i+1]) ? h[2*i+1] - '0' : (tolower(h[2*i+1]) - 'a' + 10)) : -1;
            if (a < 0 || d < 0) { free(b); return; }
            b[i] = (unsigned char)(a * 16 + d);
        }
        int ok = send_frame(c, 2, b, hl / 2); free(b);
        *result = value_bool(ok);
    } else {
        size_t n = strlen(args[1].as.string);
        if (n > g_max_message || !utf8_ok((const unsigned char *)args[1].as.string, n)) return;
        *result = value_bool(send_frame(c, 1, (const unsigned char *)args[1].as.string, n));
    }
}
void fn_ws_close(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    *result = value_bool(0);
    if (argc != 3 || args[0].type != VAL_NUMBER || args[1].type != VAL_NUMBER || args[2].type != VAL_STRING) return;
    Ws *c = ws_by_id((unsigned long)args[0].as.number);
    int code = (int)args[1].as.number;
    if (!c || c->closing || c->doomed || !valid_close_code(code) || !utf8_ok((const unsigned char *)args[2].as.string, strlen(args[2].as.string))) return;
    start_close(c, code, args[2].as.string);
    *result = value_bool(1);
}
void fn_ws_broadcast(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    /* _ws_broadcast(route_or_nil, text, except_id) -> number of connections it was sent to */
    *result = value_number(0);
    if (argc != 3 || (args[0].type != VAL_NIL && args[0].type != VAL_STRING) || args[1].type != VAL_STRING || args[2].type != VAL_NUMBER) return;
    size_t n = strlen(args[1].as.string);
    if (n > g_max_message || !utf8_ok((const unsigned char *)args[1].as.string, n)) return;
    int sent = 0;
    for (int i = 0; i < WS_HARD_MAX_CONNS; i++) {
        Ws *c = &g_ws[i];
        if (!c->used || c->closing || c->doomed || (double)c->id == args[2].as.number) continue;
        if (args[0].type == VAL_STRING && strcmp(c->route, args[0].as.string) != 0) continue;
        if (send_frame(c, 1, (const unsigned char *)args[1].as.string, n)) sent++;
    }
    *result = value_number(sent);
}
void fn_ws_count(Value *result, Interpreter *interp, int argc, Value *args) { (void)interp; (void)argc; (void)args; *result = value_number(g_ws_n); }
void fn_ws_peer(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    *result = value_nil();
    if (argc != 1 || args[0].type != VAL_NUMBER) return;
    Ws *c = ws_by_id((unsigned long)args[0].as.number);
    if (!c) return;
    Value m = value_map_empty();
    map_set(&m, "ip", value_string(c->ip)); map_set(&m, "path", value_string(c->route));
    *result = m;
}
void fn_ws_configure(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    /* _ws_configure(max_conns, max_message, ping_s, idle_s, max_outbuf) -> bool; 0 = keep the current value */
    *result = value_bool(0);
    if (argc != 5) return;
    for (int i = 0; i < 5; i++) if (args[i].type != VAL_NUMBER || args[i].as.number < 0 || args[i].as.number != (double)(long)args[i].as.number) return;
    long mc = (long)args[0].as.number, mm = (long)args[1].as.number, pi = (long)args[2].as.number, id = (long)args[3].as.number, ob = (long)args[4].as.number;
    if (mc > WS_HARD_MAX_CONNS || mm > 64 * 1024 * 1024 || pi > 86400 || id > 86400 || ob > 256 * 1024 * 1024) return;
    if (mc) g_max_conns = (int)mc;
    if (mm) g_max_message = (size_t)mm;
    if (pi) g_ping_s = (int)pi;
    if (id) g_idle_s = (int)id;
    if (ob) g_max_outbuf = (size_t)ob;
    *result = value_bool(1);
}
void fn_ws_native_info(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp; (void)argc; (void)args;
    Value m = value_map_empty();
    map_set(&m, "max_conns", value_number(g_max_conns)); map_set(&m, "max_message", value_number((double)g_max_message));
    map_set(&m, "ping_s", value_number(g_ping_s)); map_set(&m, "idle_s", value_number(g_idle_s)); map_set(&m, "max_outbuf", value_number((double)g_max_outbuf));
    map_set(&m, "open", value_number(g_ws_n));
    *result = m;
}

void ws_register_natives(Environment *env) {
    env_define(env, "_ws_send",       value_native("_ws_send",       fn_ws_send));
    env_define(env, "_ws_close",      value_native("_ws_close",      fn_ws_close));
    env_define(env, "_ws_broadcast",  value_native("_ws_broadcast",  fn_ws_broadcast));
    env_define(env, "_ws_count",      value_native("_ws_count",      fn_ws_count));
    env_define(env, "_ws_peer",       value_native("_ws_peer",       fn_ws_peer));
    env_define(env, "_ws_configure",  value_native("_ws_configure",  fn_ws_configure));
    env_define(env, "_ws_native_info", value_native("_ws_native_info", fn_ws_native_info));
}
void ws_register_natives_vm(VM *vm) {
    vm_global_set_native(vm, "_ws_send",       fn_ws_send);
    vm_global_set_native(vm, "_ws_close",      fn_ws_close);
    vm_global_set_native(vm, "_ws_broadcast",  fn_ws_broadcast);
    vm_global_set_native(vm, "_ws_count",      fn_ws_count);
    vm_global_set_native(vm, "_ws_peer",       fn_ws_peer);
    vm_global_set_native(vm, "_ws_configure",  fn_ws_configure);
    vm_global_set_native(vm, "_ws_native_info", fn_ws_native_info);
}
