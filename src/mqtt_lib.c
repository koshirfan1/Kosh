/*
 * mqtt_lib - an MQTT 3.1.1 client (QoS 0 and 1) on top of net_lib (TCP, TLS).
 *
 * Natives (used by packages/mqtt; all return a map {"ok": bool, "error": string, ...} and never raise):
 *   _mqtt_connect(host, port, opts, password)      -> {ok, handle}
 *   _mqtt_publish(h, topic, payload, payload_hex, qos, retain, timeout_ms)
 *   _mqtt_subscribe(h, filter, qos, timeout_ms)     _mqtt_unsubscribe(h, filter, timeout_ms)
 *   _mqtt_receive(h, timeout_ms)                    -> {ok, got, topic, payload, payload_hex, qos, retain, dup, dropped}
 *   _mqtt_disconnect(h)                              _mqtt_info()
 *
 * Safety rules enforced here:
 *   - TLS is the default; a plain-text connection needs opts.allow_plaintext (credentials are never sent in
 *     clear text otherwise);
 *   - every packet is validated: remaining-length encoding, a size cap (opts.max_packet, default 1 MB), flags,
 *     UTF-8-string lengths, no NUL in topics, packet-id echoes, QoS <= 1 (a broker that sends QoS 2 is cut off);
 *   - topics for PUBLISH may not contain wildcards, filters follow the MQTT wildcard grammar;
 *   - all waits are deadline based; keep-alive pings are sent and a silent broker is detected;
 *   - the receive queue is bounded (256 messages): overflow drops the newest and counts them in "dropped".
 * Payloads are binary-safe: pass them as hex (payload_hex) or read payload_hex back; "payload" is the same
 * bytes as text, cut at the first NUL byte (a Kosh string limit).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#include "mqtt_lib.h"
#include "net_lib.h"
#include "vm.h"

#define MQ_MAX 16
#define MQ_QUEUE 256
#define MQ_MAX_PACKET_DEFAULT (1024 * 1024)

typedef struct { char *topic; unsigned char *payload; size_t plen; int qos, retain, dup; } MqMsg;
typedef struct {
    int used, slot; unsigned gen;
    int keepalive_s;
    unsigned long long last_tx, last_rx;
    int ping_outstanding;
    unsigned pid;
    size_t max_packet;
    unsigned char *rbuf; size_t rlen, rcap;
    MqMsg q[MQ_QUEUE]; int qhead, qcount; unsigned long dropped;
} Mq;
static Mq g_mq[MQ_MAX];

static Value mq_res(int ok, const char *err) {
    Value m = value_map_empty();
    map_set(&m, "ok", value_bool(ok));
    map_set(&m, "error", value_string(err ? err : ""));
    return m;
}

/* ---------------------------------------------------------------- byte buffer */
typedef struct { unsigned char *p; size_t len, cap; } Bb;
static int bb_add(Bb *b, const void *d, size_t n) {
    if (b->len + n > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->len + n) nc *= 2;
        unsigned char *np = realloc(b->p, nc);
        if (!np) return 0;
        b->p = np; b->cap = nc;
    }
    memcpy(b->p + b->len, d, n); b->len += n; return 1;
}
static int bb_u8(Bb *b, unsigned v) { unsigned char c = (unsigned char)v; return bb_add(b, &c, 1); }
static int bb_u16(Bb *b, unsigned v) { unsigned char c[2] = { (unsigned char)(v >> 8), (unsigned char)v }; return bb_add(b, c, 2); }
static int bb_str(Bb *b, const char *s) { size_t n = strlen(s); return n <= 65535 && bb_u16(b, (unsigned)n) && bb_add(b, s, n); }
static int bb_varint(Bb *b, size_t v) {
    do { unsigned char d = v % 128; v /= 128; if (v) d |= 128; if (!bb_u8(b, d)) return 0; } while (v);
    return 1;
}

/* ---------------------------------------------------------------- validation */
/* "a/b/c" for PUBLISH: not empty, no NUL (a C string cannot hold one), no wildcards */
static int mq_valid_topic(const char *t) {
    size_t n = strlen(t);
    if (n == 0 || n > 65535) return 0;
    for (size_t i = 0; i < n; i++) if (t[i] == '+' || t[i] == '#') return 0;
    return 1;
}
/* filters: '+' is a whole level, '#' only as the last level */
static int mq_valid_filter(const char *f) {
    size_t n = strlen(f);
    if (n == 0 || n > 65535) return 0;
    for (size_t i = 0; i < n; i++) {
        if (f[i] == '#') { if (i != n - 1 || (i > 0 && f[i - 1] != '/')) return 0; }
        if (f[i] == '+') { if ((i > 0 && f[i - 1] != '/') || (i + 1 < n && f[i + 1] != '/')) return 0; }
    }
    return 1;
}
static int hexval(char c) { if (c >= '0' && c <= '9') return c - '0'; if (c >= 'a' && c <= 'f') return c - 'a' + 10; if (c >= 'A' && c <= 'F') return c - 'A' + 10; return -1; }

/* ---------------------------------------------------------------- handles */
static Value mq_handle(int idx) {
    Value h = value_map_empty();
    map_set(&h, "mqtt", value_number(idx));
    map_set(&h, "gen", value_number((double)g_mq[idx].gen));
    return h;
}
static Mq *mq_resolve(Value v, char *err, size_t el) {
    if (v.type == VAL_MAP) {
        Value *i = map_get(&v, "mqtt"), *g = map_get(&v, "gen");
        if (i && g && i->type == VAL_NUMBER && g->type == VAL_NUMBER) {
            int idx = (int)i->as.number;
            if (idx >= 0 && idx < MQ_MAX && g_mq[idx].used && net_alive(g_mq[idx].slot, g_mq[idx].gen) && (double)g_mq[idx].gen == g->as.number)
                return &g_mq[idx];
        }
    }
    snprintf(err, el, "not an open MQTT connection (closed, lost, or not made by mqtt_connect)");
    return NULL;
}
static void mq_free_msg(MqMsg *m) { free(m->topic); free(m->payload); m->topic = NULL; m->payload = NULL; }
static void mq_drop(Mq *c) {
    for (int i = 0; i < c->qcount; i++) mq_free_msg(&c->q[(c->qhead + i) % MQ_QUEUE]);
    free(c->rbuf);
    net_close(c->slot);
    memset(c, 0, sizeof *c);
}

/* ---------------------------------------------------------------- packet I/O */
static int mq_send(Mq *c, const Bb *b, int timeout_ms) {
    if (!net_send_all(c->slot, b->p, b->len, timeout_ms)) return 0;
    c->last_tx = net_now_ms();
    return 1;
}
/* 1 = a whole packet was read, 0 = nothing complete within the time, -1 = error (msg in err) */
static int mq_read_packet(Mq *c, unsigned long long deadline, int *type, int *flags, unsigned char **body, size_t *blen, char *err, size_t el) {
    for (;;) {
        if (c->rlen >= 2) {
            size_t rem = 0, mult = 1, i = 1; int done = 0;
            while (i < c->rlen && i <= 4) {
                unsigned char d = c->rbuf[i++];
                rem += (size_t)(d & 127) * mult; mult *= 128;
                if (!(d & 128)) { done = 1; break; }
            }
            if (!done && i > 4) { snprintf(err, el, "malformed packet (remaining length is longer than 4 bytes)"); return -1; }
            if (done) {
                if (rem > c->max_packet) { snprintf(err, el, "the broker sent a packet larger than max_packet (%zu bytes)", c->max_packet); return -1; }
                if (c->rlen >= i + rem) {
                    *type = c->rbuf[0] >> 4; *flags = c->rbuf[0] & 15;
                    *body = malloc(rem ? rem : 1);
                    if (!*body) { snprintf(err, el, "out of memory"); return -1; }
                    memcpy(*body, c->rbuf + i, rem); *blen = rem;
                    memmove(c->rbuf, c->rbuf + i + rem, c->rlen - i - rem);
                    c->rlen -= i + rem;
                    c->last_rx = net_now_ms();
                    return 1;
                }
            }
        }
        unsigned long long now = net_now_ms();
        int wait = now >= deadline ? 0 : (int)(deadline - now);
        if (c->rcap - c->rlen < 4096) {
            size_t nc = c->rcap ? c->rcap * 2 : 8192;
            unsigned char *np = realloc(c->rbuf, nc);
            if (!np) { snprintf(err, el, "out of memory"); return -1; }
            c->rbuf = np; c->rcap = nc;
        }
        long n = net_recv(c->slot, c->rbuf + c->rlen, c->rcap - c->rlen, wait);
        if (n < 0) { snprintf(err, el, "%s", net_error(c->slot)); return -1; }
        if (n == 0) return 0;
        c->rlen += (size_t)n;
    }
}

static int mq_queue_push(Mq *c, const char *topic, size_t tl, const unsigned char *pl, size_t pn, int qos, int retain, int dup) {
    if (c->qcount >= MQ_QUEUE) { c->dropped++; return 1; }
    MqMsg *m = &c->q[(c->qhead + c->qcount) % MQ_QUEUE];
    m->topic = malloc(tl + 1); m->payload = malloc(pn ? pn : 1);
    if (!m->topic || !m->payload) { free(m->topic); free(m->payload); m->topic = NULL; m->payload = NULL; return 0; }
    memcpy(m->topic, topic, tl); m->topic[tl] = 0;
    memcpy(m->payload, pl, pn); m->plen = pn; m->qos = qos; m->retain = retain; m->dup = dup;
    c->qcount++;
    return 1;
}

/* processes one packet that is not the one a caller is waiting for. Returns 0 on a protocol error. */
static int mq_handle_other(Mq *c, int type, int flags, const unsigned char *b, size_t n, char *err, size_t el) {
    if (type == 13) { c->ping_outstanding = 0; return 1; }                       /* PINGRESP */
    if (type == 14) { snprintf(err, el, "the broker closed the session"); return 0; }
    if (type == 3) {                                                             /* PUBLISH */
        int qos = (flags >> 1) & 3, retain = flags & 1, dup = (flags >> 3) & 1;
        if (qos == 3) { snprintf(err, el, "protocol error: PUBLISH with QoS 3"); return 0; }
        if (qos == 2) { snprintf(err, el, "the broker sent a QoS 2 message; this client supports QoS 0 and 1 only"); return 0; }
        if (n < 2) { snprintf(err, el, "protocol error: short PUBLISH"); return 0; }
        size_t tl = ((size_t)b[0] << 8) | b[1], off = 2;
        if (tl == 0 || off + tl > n) { snprintf(err, el, "protocol error: bad topic length in PUBLISH"); return 0; }
        const unsigned char *topic = b + off; off += tl;
        for (size_t i = 0; i < tl; i++) if (topic[i] == 0) { snprintf(err, el, "protocol error: NUL in a topic"); return 0; }
        unsigned pid = 0;
        if (qos == 1) { if (off + 2 > n) { snprintf(err, el, "protocol error: PUBLISH without packet id"); return 0; } pid = ((unsigned)b[off] << 8) | b[off + 1]; off += 2; }
        if (!mq_queue_push(c, (const char *)topic, tl, b + off, n - off, qos, retain, dup)) { snprintf(err, el, "out of memory"); return 0; }
        if (qos == 1) {
            Bb ack = {0};
            bb_u8(&ack, 0x40); bb_u8(&ack, 2); bb_u16(&ack, pid);
            int ok = mq_send(c, &ack, 5000); free(ack.p);
            if (!ok) { snprintf(err, el, "%s", net_error(c->slot)); return 0; }
        }
        return 1;
    }
    if (type == 4 || type == 9 || type == 11) return 1;                           /* late ack: ignore */
    snprintf(err, el, "protocol error: unexpected packet type %d", type);
    return 0;
}

/* waits for packet `want` (and, if want_pid >= 0, with that id); other packets are processed meanwhile */
static int mq_wait(Mq *c, int want, int want_pid, int timeout_ms, unsigned char **body, size_t *blen, char *err, size_t el) {
    unsigned long long deadline = net_now_ms() + (unsigned long long)timeout_ms;
    for (;;) {
        int type, flags; unsigned char *b = NULL; size_t n = 0;
        int r = mq_read_packet(c, deadline, &type, &flags, &b, &n, err, el);
        if (r < 0) return 0;
        if (r == 0) { snprintf(err, el, "timed out waiting for the broker's reply"); return 0; }
        if (type == want && (want_pid < 0 || (n >= 2 && (int)(((unsigned)b[0] << 8) | b[1]) == want_pid))) { *body = b; *blen = n; return 1; }
        int ok = mq_handle_other(c, type, flags, b, n, err, el);
        free(b);
        if (!ok) return 0;
    }
}

static unsigned mq_next_pid(Mq *c) { c->pid = (c->pid % 65535) + 1; return c->pid; }

/* ---------------------------------------------------------------- argument helpers */
static Value *opt(Value o, const char *k) { return o.type == VAL_MAP ? map_get(&o, k) : NULL; }
static int opt_int(Value o, const char *k, int d, int lo, int hi, int *out) {
    Value *v = opt(o, k);
    if (!v || v->type == VAL_NIL) { *out = d; return 1; }
    if (v->type != VAL_NUMBER || v->as.number != (double)(long)v->as.number || v->as.number < lo || v->as.number > hi) return 0;
    *out = (int)v->as.number; return 1;
}
static int opt_bool(Value o, const char *k, int d) { Value *v = opt(o, k); return (v && v->type == VAL_BOOL) ? v->as.boolean : d; }
static int clean_str(const char *s, size_t max) { size_t n = strlen(s); if (n > max) return 0; for (size_t i = 0; i < n; i++) if ((unsigned char)s[i] < 0x20 || s[i] == 0x7f) return 0; return 1; }

/* ---------------------------------------------------------------- natives */
void fn_mqtt_connect(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    char err[300] = "";
    if (argc != 4 || args[0].type != VAL_STRING || args[1].type != VAL_NUMBER) { *result = mq_res(0, "bad arguments"); return; }
    const char *host = args[0].as.string; Value o = args[2];
    const char *pass = args[3].type == VAL_STRING ? args[3].as.string : NULL;
    double portd = args[1].as.number;
    if (portd != (double)(long)portd || portd < 1 || portd > 65535) { *result = mq_res(0, "port must be a whole number from 1 to 65535"); return; }
    int tls = opt_bool(o, "tls", 1), plain_ok = opt_bool(o, "allow_plaintext", 0);
    int keepalive, connect_s, timeout_s, max_packet;
    if (!opt_int(o, "keepalive_s", 60, 1, 65535, &keepalive) || !opt_int(o, "connect_s", 10, 1, 120, &connect_s) ||
        !opt_int(o, "timeout_s", 15, 1, 600, &timeout_s) || !opt_int(o, "max_packet", MQ_MAX_PACKET_DEFAULT, 128, 16 * 1024 * 1024, &max_packet)) {
        *result = mq_res(0, "bad option value"); return;
    }
    if (!tls && !plain_ok) { *result = mq_res(0, "refused: a plain-text MQTT connection sends everything (including any password) unencrypted; use TLS (port 8883) or pass allow_plaintext: true if you really mean it"); return; }
    const char *ca = NULL; Value *cav = opt(o, "ca_cert");
    if (cav && cav->type == VAL_STRING) { if (!clean_str(cav->as.string, 1000)) { *result = mq_res(0, "bad ca_cert path"); return; } ca = cav->as.string; }
    const char *user = NULL; Value *uv = opt(o, "username");
    if (uv && uv->type == VAL_STRING) { if (!clean_str(uv->as.string, 1000)) { *result = mq_res(0, "invalid username"); return; } user = uv->as.string; }
    if (pass && (!user || strlen(pass) > 65535)) { *result = mq_res(0, "a password needs a username"); return; }
    char cid[80]; Value *cv = opt(o, "client_id");
    if (cv && cv->type == VAL_STRING) { if (!clean_str(cv->as.string, 200) || !cv->as.string[0]) { *result = mq_res(0, "invalid client_id"); return; } snprintf(cid, sizeof cid, "%s", cv->as.string); }
    else {
        /* unique per process and per call: two clients in one program must never share an id, because a
         * broker disconnects the older one when a second client connects with the same id */
        static unsigned counter = 0;
#ifdef _WIN32
        unsigned pidv = (unsigned)GetCurrentProcessId();
#else
        unsigned pidv = (unsigned)getpid();
#endif
        snprintf(cid, sizeof cid, "kosh-%08x-%x-%x", (unsigned)time(NULL), pidv & 0xffff, ++counter);
    }
    int clean = opt_bool(o, "clean_session", 1);

    int idx = -1;
    for (int i = 0; i < MQ_MAX; i++) if (!g_mq[i].used) { idx = i; break; }
    if (idx < 0) { *result = mq_res(0, "too many MQTT connections (max 16)"); return; }
    NetOpts no; memset(&no, 0, sizeof no);
    no.tls = tls; no.ca_cert = ca; no.connect_ms = connect_s * 1000; no.handshake_ms = timeout_s * 1000;
    int slot = net_connect(host, (int)portd, &no, err, sizeof err);
    if (slot < 0) { *result = mq_res(0, err); return; }
    Mq *c = &g_mq[idx];
    memset(c, 0, sizeof *c);
    c->used = 1; c->slot = slot; c->gen = net_gen(slot); c->keepalive_s = keepalive; c->max_packet = (size_t)max_packet;
    c->last_tx = c->last_rx = net_now_ms();

    Bb vh = {0}, pk = {0};
    int ok = bb_str(&vh, "MQTT") && bb_u8(&vh, 4);
    unsigned fl = (clean ? 2 : 0) | (user ? 0x80 : 0) | (pass ? 0x40 : 0);
    ok = ok && bb_u8(&vh, fl) && bb_u16(&vh, (unsigned)keepalive) && bb_str(&vh, cid);
    if (ok && user) ok = bb_str(&vh, user);
    if (ok && pass) ok = bb_str(&vh, pass);
    ok = ok && bb_u8(&pk, 0x10) && bb_varint(&pk, vh.len) && bb_add(&pk, vh.p, vh.len);
    if (vh.p) memset(vh.p, 0, vh.len);                                   /* it held the password */
    free(vh.p);
    if (!ok || !mq_send(c, &pk, timeout_s * 1000)) { free(pk.p); snprintf(err, sizeof err, "could not send CONNECT: %s", net_error(slot)); mq_drop(c); *result = mq_res(0, err); return; }
    if (pk.p) memset(pk.p, 0, pk.len);
    free(pk.p);
    unsigned char *b = NULL; size_t n = 0;
    if (!mq_wait(c, 2, -1, timeout_s * 1000, &b, &n, err, sizeof err)) { mq_drop(c); *result = mq_res(0, err); return; }
    int rc = (n >= 2) ? b[1] : 255;
    free(b);
    if (n != 2 || rc != 0) {
        static const char *why[] = { "accepted", "the broker does not support MQTT 3.1.1", "client id rejected", "broker unavailable", "bad user name or password", "not authorized" };
        snprintf(err, sizeof err, "the broker refused the connection: %s", rc >= 0 && rc <= 5 ? why[rc] : "unknown reason");
        mq_drop(c); *result = mq_res(0, err); return;
    }
    Value r = mq_res(1, "");
    map_set(&r, "handle", mq_handle(idx));
    map_set(&r, "client_id", value_string(cid));
    map_set(&r, "tls", value_bool(tls));
    *result = r;
}

void fn_mqtt_publish(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    char err[300] = "";
    if (argc != 7 || args[1].type != VAL_STRING || args[2].type != VAL_STRING || (args[3].type != VAL_NIL && args[3].type != VAL_STRING) ||
        args[4].type != VAL_NUMBER || args[5].type != VAL_BOOL || args[6].type != VAL_NUMBER) { *result = mq_res(0, "bad arguments"); return; }
    Mq *c = mq_resolve(args[0], err, sizeof err);
    if (!c) { *result = mq_res(0, err); return; }
    const char *topic = args[1].as.string;
    int qos = (int)args[4].as.number, retain = args[5].as.boolean, tmo = (int)args[6].as.number;
    if (qos != 0 && qos != 1) { *result = mq_res(0, "qos must be 0 or 1"); return; }
    if (tmo < 1 || tmo > 600000) { *result = mq_res(0, "timeout out of range"); return; }
    if (!mq_valid_topic(topic)) { *result = mq_res(0, "invalid topic (empty, too long, or contains a + or # wildcard)"); return; }
    unsigned char *payload; size_t pn;
    unsigned char *hexbuf = NULL;
    if (args[3].type == VAL_STRING) {
        const char *h = args[3].as.string; size_t hl = strlen(h);
        if (hl % 2) { *result = mq_res(0, "payload_hex has an odd length"); return; }
        pn = hl / 2;
        if (pn > c->max_packet) { *result = mq_res(0, "payload larger than max_packet"); return; }
        hexbuf = malloc(pn ? pn : 1);
        if (!hexbuf) { *result = mq_res(0, "out of memory"); return; }
        for (size_t i = 0; i < pn; i++) { int a = hexval(h[2*i]), b2 = hexval(h[2*i+1]); if (a < 0 || b2 < 0) { free(hexbuf); *result = mq_res(0, "payload_hex has a non-hex character"); return; } hexbuf[i] = (unsigned char)(a * 16 + b2); }
        payload = hexbuf;
    } else { payload = (unsigned char *)args[2].as.string; pn = strlen(args[2].as.string); if (pn > c->max_packet) { *result = mq_res(0, "payload larger than max_packet"); return; } }
    unsigned pid = qos ? mq_next_pid(c) : 0;
    Bb body = {0}, pk = {0};
    int ok = bb_str(&body, topic) && (!qos || bb_u16(&body, pid)) && bb_add(&body, payload, pn);
    ok = ok && bb_u8(&pk, 0x30 | (qos << 1) | (retain ? 1 : 0)) && bb_varint(&pk, body.len) && bb_add(&pk, body.p, body.len);
    free(body.p); free(hexbuf);
    if (!ok) { free(pk.p); *result = mq_res(0, "out of memory or message too large"); return; }
    if (pk.len > c->max_packet + 70000) { free(pk.p); *result = mq_res(0, "message too large"); return; }
    if (!mq_send(c, &pk, tmo)) { snprintf(err, sizeof err, "send failed: %s", net_error(c->slot)); free(pk.p); mq_drop(c); *result = mq_res(0, err); return; }
    free(pk.p);
    if (qos) {
        unsigned char *b = NULL; size_t n = 0;
        if (!mq_wait(c, 4, (int)pid, tmo, &b, &n, err, sizeof err)) { *result = mq_res(0, err); if (net_alive(c->slot, c->gen) == 0 || strstr(err, "timed out") == NULL) mq_drop(c); return; }
        free(b);
    }
    *result = mq_res(1, "");
}

static void mq_sub_common(Value *result, int argc, Value *args, int unsub) {
    char err[300] = "";
    if (argc != (unsub ? 3 : 4) || args[1].type != VAL_STRING || (!unsub && args[2].type != VAL_NUMBER) || args[argc - 1].type != VAL_NUMBER) { *result = mq_res(0, "bad arguments"); return; }
    Mq *c = mq_resolve(args[0], err, sizeof err);
    if (!c) { *result = mq_res(0, err); return; }
    const char *f = args[1].as.string;
    int qos = unsub ? 0 : (int)args[2].as.number, tmo = (int)args[argc - 1].as.number;
    if (!mq_valid_filter(f)) { *result = mq_res(0, "invalid topic filter (wildcards: + is a whole level, # only at the end)"); return; }
    if (qos != 0 && qos != 1) { *result = mq_res(0, "qos must be 0 or 1"); return; }
    if (tmo < 1 || tmo > 600000) { *result = mq_res(0, "timeout out of range"); return; }
    unsigned pid = mq_next_pid(c);
    Bb body = {0}, pk = {0};
    int ok = bb_u16(&body, pid) && bb_str(&body, f) && (unsub || bb_u8(&body, (unsigned)qos));
    ok = ok && bb_u8(&pk, unsub ? 0xA2 : 0x82) && bb_varint(&pk, body.len) && bb_add(&pk, body.p, body.len);
    free(body.p);
    if (!ok || !mq_send(c, &pk, tmo)) { free(pk.p); snprintf(err, sizeof err, "send failed: %s", net_error(c->slot)); mq_drop(c); *result = mq_res(0, err); return; }
    free(pk.p);
    unsigned char *b = NULL; size_t n = 0;
    if (!mq_wait(c, unsub ? 11 : 9, (int)pid, tmo, &b, &n, err, sizeof err)) { *result = mq_res(0, err); if (strstr(err, "timed out") == NULL) mq_drop(c); return; }
    int granted = (!unsub && n >= 3) ? b[2] : 0;
    free(b);
    if (!unsub && (granted == 0x80 || n != 3)) { *result = mq_res(0, "the broker refused the subscription"); return; }
    Value r = mq_res(1, "");
    if (!unsub) map_set(&r, "granted_qos", value_number(granted));
    *result = r;
}
void fn_mqtt_subscribe(Value *result, Interpreter *interp, int argc, Value *args) { (void)interp; mq_sub_common(result, argc, args, 0); }
void fn_mqtt_unsubscribe(Value *result, Interpreter *interp, int argc, Value *args) { (void)interp; mq_sub_common(result, argc, args, 1); }

void fn_mqtt_receive(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    char err[300] = "";
    if (argc != 2 || args[1].type != VAL_NUMBER) { *result = mq_res(0, "bad arguments"); return; }
    Mq *c = mq_resolve(args[0], err, sizeof err);
    if (!c) { *result = mq_res(0, err); return; }
    int tmo = (int)args[1].as.number;
    if (tmo < 0 || tmo > 600000) { *result = mq_res(0, "timeout out of range"); return; }
    unsigned long long deadline = net_now_ms() + (unsigned long long)tmo;
    for (;;) {
        if (c->qcount > 0) {
            MqMsg *m = &c->q[c->qhead];
            Value r = mq_res(1, "");
            map_set(&r, "got", value_bool(1));
            map_set(&r, "topic", value_string(m->topic));
            char *txt = malloc(m->plen + 1), *hex = malloc(m->plen * 2 + 1);
            if (txt && hex) {
                memcpy(txt, m->payload, m->plen); txt[m->plen] = 0;
                for (size_t i = 0; i < m->plen; i++) snprintf(hex + 2 * i, 3, "%02x", m->payload[i]);
                hex[m->plen * 2] = 0;
                map_set(&r, "payload", value_string(txt));
                map_set(&r, "payload_hex", value_string(hex));
            }
            free(txt); free(hex);
            map_set(&r, "payload_len", value_number((double)m->plen));
            map_set(&r, "qos", value_number(m->qos)); map_set(&r, "retain", value_bool(m->retain)); map_set(&r, "dup", value_bool(m->dup));
            map_set(&r, "dropped", value_number((double)c->dropped));
            mq_free_msg(m);
            c->qhead = (c->qhead + 1) % MQ_QUEUE; c->qcount--;
            *result = r; return;
        }
        unsigned long long now = net_now_ms();
        /* keep-alive: ping when half the interval passed without traffic; a silent broker is an error */
        unsigned long long idle_ms = (unsigned long long)c->keepalive_s * 500ULL;
        if (!c->ping_outstanding && now - c->last_tx >= idle_ms) {
            Bb p = {0}; bb_u8(&p, 0xC0); bb_u8(&p, 0);
            int ok = mq_send(c, &p, 5000); free(p.p);
            if (!ok) { snprintf(err, sizeof err, "%s", net_error(c->slot)); mq_drop(c); *result = mq_res(0, err); return; }
            c->ping_outstanding = 1;
        }
        if (c->ping_outstanding && now - c->last_rx > (unsigned long long)c->keepalive_s * 1500ULL) {
            mq_drop(c); *result = mq_res(0, "the broker stopped answering (keep-alive timeout)"); return;
        }
        unsigned long long slice_end = now + 500; if (slice_end > deadline) slice_end = deadline;
        int type, flags; unsigned char *b = NULL; size_t n = 0;
        int r = mq_read_packet(c, slice_end, &type, &flags, &b, &n, err, sizeof err);
        if (r < 0) { mq_drop(c); *result = mq_res(0, err); return; }
        if (r == 1) {
            int ok = mq_handle_other(c, type, flags, b, n, err, sizeof err);
            free(b);
            if (!ok) { mq_drop(c); *result = mq_res(0, err); return; }
            continue;
        }
        if (net_now_ms() >= deadline) { Value t = mq_res(1, ""); map_set(&t, "got", value_bool(0)); map_set(&t, "dropped", value_number((double)c->dropped)); *result = t; return; }
    }
}

void fn_mqtt_disconnect(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp;
    char err[200] = "";
    *result = value_bool(0);
    if (argc != 1) return;
    Mq *c = mq_resolve(args[0], err, sizeof err);
    if (!c) return;
    Bb p = {0}; bb_u8(&p, 0xE0); bb_u8(&p, 0);
    mq_send(c, &p, 1000); free(p.p);
    mq_drop(c);
    *result = value_bool(1);
}

void fn_mqtt_info(Value *result, Interpreter *interp, int argc, Value *args) {
    (void)interp; (void)argc; (void)args;
    Value m = value_map_empty();
    const char *v = net_tls_version();
    map_set(&m, "tls", value_bool(v != NULL));
    map_set(&m, "tls_version", value_string(v ? v : ""));
    *result = m;
}

void mqtt_register_all(Environment *env) {
    env_define(env, "_mqtt_connect",     value_native("_mqtt_connect",     fn_mqtt_connect));
    env_define(env, "_mqtt_publish",     value_native("_mqtt_publish",     fn_mqtt_publish));
    env_define(env, "_mqtt_subscribe",   value_native("_mqtt_subscribe",   fn_mqtt_subscribe));
    env_define(env, "_mqtt_unsubscribe", value_native("_mqtt_unsubscribe", fn_mqtt_unsubscribe));
    env_define(env, "_mqtt_receive",     value_native("_mqtt_receive",     fn_mqtt_receive));
    env_define(env, "_mqtt_disconnect",  value_native("_mqtt_disconnect",  fn_mqtt_disconnect));
    env_define(env, "_mqtt_info",        value_native("_mqtt_info",        fn_mqtt_info));
}
void mqtt_register_all_vm(VM *vm) {
    vm_global_set_native(vm, "_mqtt_connect",     fn_mqtt_connect);
    vm_global_set_native(vm, "_mqtt_publish",     fn_mqtt_publish);
    vm_global_set_native(vm, "_mqtt_subscribe",   fn_mqtt_subscribe);
    vm_global_set_native(vm, "_mqtt_unsubscribe", fn_mqtt_unsubscribe);
    vm_global_set_native(vm, "_mqtt_receive",     fn_mqtt_receive);
    vm_global_set_native(vm, "_mqtt_disconnect",  fn_mqtt_disconnect);
    vm_global_set_native(vm, "_mqtt_info",        fn_mqtt_info);
}
