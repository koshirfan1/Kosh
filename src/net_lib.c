/* See net_lib.h. POSIX sockets or Winsock; TLS through OpenSSL when built with -DKOSH_TLS. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include "net_lib.h"

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  typedef SOCKET net_sock;
  #define NET_INVALID INVALID_SOCKET
  #define net_closesock closesocket
  static int net_would_block(void) { int e = WSAGetLastError(); return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEINTR; }
  static void net_set_nonblock(net_sock s) { u_long m = 1; ioctlsocket(s, FIONBIO, &m); }
  static int net_poll1(net_sock s, int want_write, int ms) {
      WSAPOLLFD p; p.fd = s; p.events = want_write ? POLLWRNORM : POLLRDNORM; p.revents = 0;
      int r = WSAPoll(&p, 1, ms);
      return r < 0 ? -1 : (r == 0 ? 0 : 1);
  }
  static void net_wsa_init(void) { static int done = 0; if (!done) { WSADATA d; WSAStartup(MAKEWORD(2, 2), &d); done = 1; } }
#else
  #include <unistd.h>
  #include <fcntl.h>
  #include <poll.h>
  #include <signal.h>
  #include <sys/types.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <arpa/inet.h>
  #include <netdb.h>
  typedef int net_sock;
  #define NET_INVALID (-1)
  #define net_closesock close
  static int net_would_block(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR; }
  static void net_set_nonblock(net_sock s) { int f = fcntl(s, F_GETFL, 0); fcntl(s, F_SETFL, f | O_NONBLOCK); }
  static int net_poll1(net_sock s, int want_write, int ms) {
      struct pollfd p; p.fd = s; p.events = want_write ? POLLOUT : POLLIN; p.revents = 0;
      int r = poll(&p, 1, ms);
      if (r < 0) return errno == EINTR ? 0 : -1;
      return r == 0 ? 0 : 1;
  }
  static void net_wsa_init(void) { signal(SIGPIPE, SIG_IGN); }
#endif

#ifdef KOSH_TLS
  #include <openssl/ssl.h>
  #include <openssl/err.h>
  #include <openssl/x509v3.h>
  #include <openssl/x509.h>
  #ifdef _WIN32
    #include <wincrypt.h>
  #endif
#endif

typedef struct {
    int used;
    unsigned gen;
    net_sock fd;
    int tls;
#ifdef KOSH_TLS
    SSL_CTX *ctx;
    SSL *ssl;
#endif
    char err[256];
} NetConn;

static NetConn g_net[NET_MAX_CONNS];
static unsigned g_net_gen = 1;

unsigned long long net_now_ms(void) {
#ifdef _WIN32
    return (unsigned long long)GetTickCount64();
#else
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000ULL + (unsigned long long)t.tv_nsec / 1000000ULL;
#endif
}

static void net_seterr(NetConn *c, const char *fmt, const char *a) {
    if (a) snprintf(c->err, sizeof c->err, fmt, a); else snprintf(c->err, sizeof c->err, "%s", fmt);
}

const char *net_tls_version(void) {
#ifdef KOSH_TLS
    return OpenSSL_version(OPENSSL_VERSION);
#else
    return NULL;
#endif
}

int net_valid_host(const char *h) {
    size_t n = h ? strlen(h) : 0;
    if (n == 0 || n > 253 || h[0] == '-' || h[0] == '.') return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)h[i];
        if (!(isalnum(c) || c == '.' || c == '-' || c == '_' || c == ':')) return 0;   /* ':' for IPv6 literals */
    }
    return 1;
}

int net_alive(int slot, unsigned gen) { return slot >= 0 && slot < NET_MAX_CONNS && g_net[slot].used && g_net[slot].gen == gen; }
unsigned net_gen(int slot) { return (slot >= 0 && slot < NET_MAX_CONNS) ? g_net[slot].gen : 0; }
const char *net_error(int slot) { return (slot >= 0 && slot < NET_MAX_CONNS) ? g_net[slot].err : "bad connection"; }
int net_is_tls(int slot) { return slot >= 0 && slot < NET_MAX_CONNS && g_net[slot].used && g_net[slot].tls; }

void net_close(int slot) {
    if (slot < 0 || slot >= NET_MAX_CONNS || !g_net[slot].used) return;
    NetConn *c = &g_net[slot];
#ifdef KOSH_TLS
    if (c->ssl) { SSL_shutdown(c->ssl); SSL_free(c->ssl); c->ssl = NULL; }
    if (c->ctx) { SSL_CTX_free(c->ctx); c->ctx = NULL; }
#endif
    if (c->fd != NET_INVALID) net_closesock(c->fd);
    c->fd = NET_INVALID;
    c->used = 0;
}

/* TCP connect with a deadline: tries every address the name resolves to */
static net_sock net_tcp_connect(const char *host, int port, int connect_ms, char *err, size_t el) {
    net_wsa_init();
    char portstr[16]; snprintf(portstr, sizeof portstr, "%d", port);
    struct addrinfo hints, *res = NULL, *ai;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
    int gr = getaddrinfo(host, portstr, &hints, &res);
    if (gr != 0 || !res) { snprintf(err, el, "could not resolve host name '%s'", host); return NET_INVALID; }
    unsigned long long deadline = net_now_ms() + (unsigned long long)connect_ms;
    snprintf(err, el, "could not connect to %s:%d", host, port);
    for (ai = res; ai; ai = ai->ai_next) {
        net_sock s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == NET_INVALID) continue;
        net_set_nonblock(s);
        int r = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        int ok = (r == 0);
        if (!ok && net_would_block()) {
            for (;;) {
                unsigned long long now = net_now_ms();
                if (now >= deadline) { snprintf(err, el, "connection to %s:%d timed out", host, port); break; }
                int pr = net_poll1(s, 1, (int)(deadline - now > 200 ? 200 : deadline - now));
                if (pr < 0) break;
                if (pr == 1) {
                    int soerr = 0; socklen_t sl = sizeof soerr;
                    getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&soerr, &sl);
                    if (soerr == 0) ok = 1; else snprintf(err, el, "could not connect to %s:%d (connection refused or unreachable)", host, port);
                    break;
                }
            }
        } else if (!ok) snprintf(err, el, "could not connect to %s:%d (connection refused or unreachable)", host, port);
        if (ok) {
            int one = 1;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
            setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (const char *)&one, sizeof one);
            freeaddrinfo(res);
            return s;
        }
        net_closesock(s);
        if (net_now_ms() >= deadline) break;
    }
    freeaddrinfo(res);
    return NET_INVALID;
}

#ifdef KOSH_TLS
#ifdef _WIN32
/* Windows keeps its trusted roots in the OS store, which OpenSSL does not read by itself */
static void net_load_windows_roots(SSL_CTX *ctx) {
    HCERTSTORE st = CertOpenSystemStoreA(0, "ROOT");
    if (!st) return;
    X509_STORE *xs = SSL_CTX_get_cert_store(ctx);
    PCCERT_CONTEXT pc = NULL;
    while ((pc = CertEnumCertificatesInStore(st, pc)) != NULL) {
        const unsigned char *p = pc->pbCertEncoded;
        X509 *x = d2i_X509(NULL, &p, (long)pc->cbCertEncoded);
        if (x) { X509_STORE_add_cert(xs, x); X509_free(x); }
    }
    CertCloseStore(st, 0);
}
#endif

static int net_tls_wait(NetConn *c, int rc, unsigned long long deadline, char *err, size_t el, const char *what) {
    int e = SSL_get_error(c->ssl, rc);
    if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
        unsigned long long now = net_now_ms();
        if (now >= deadline) { snprintf(err, el, "TLS %s timed out", what); return -1; }
        int pr = net_poll1(c->fd, e == SSL_ERROR_WANT_WRITE, (int)(deadline - now > 200 ? 200 : deadline - now));
        if (pr < 0) { snprintf(err, el, "TLS %s failed (socket error)", what); return -1; }
        return 1;                                       /* retry */
    }
    long vr = SSL_get_verify_result(c->ssl);
    if (vr != X509_V_OK) snprintf(err, el, "TLS certificate verification failed: %s", X509_verify_cert_error_string(vr));
    else {
        unsigned long oe = ERR_peek_last_error();
        char eb[160] = "";
        if (oe) ERR_error_string_n(oe, eb, sizeof eb);
        if (oe && ERR_GET_REASON(oe) == SSL_R_WRONG_VERSION_NUMBER)
            snprintf(err, el, "TLS %s failed: the server does not speak TLS on this port (a plain-text service?)", what);
        else
            snprintf(err, el, "TLS %s failed%s%s", what, eb[0] ? ": " : "", eb);
    }
    return -1;
}

static int net_tls_start(NetConn *c, const char *host, const NetOpts *o, char *err, size_t el) {
    c->ctx = SSL_CTX_new(TLS_client_method());
    if (!c->ctx) { snprintf(err, el, "could not create the TLS context"); return 0; }
    SSL_CTX_set_min_proto_version(c->ctx, TLS1_2_VERSION);
    SSL_CTX_set_verify(c->ctx, SSL_VERIFY_PEER, NULL);
    SSL_CTX_set_options(c->ctx, SSL_OP_NO_COMPRESSION);
    if (o->ca_cert && *o->ca_cert) {
        if (SSL_CTX_load_verify_locations(c->ctx, o->ca_cert, NULL) != 1) { snprintf(err, el, "could not read the CA certificate file"); return 0; }
    } else {
#ifdef _WIN32
        net_load_windows_roots(c->ctx);
#endif
        SSL_CTX_set_default_verify_paths(c->ctx);
    }
    c->ssl = SSL_new(c->ctx);
    if (!c->ssl) { snprintf(err, el, "could not create the TLS session"); return 0; }
    SSL_set_fd(c->ssl, (int)c->fd);
    /* host name / IP must match the certificate */
    unsigned char ipbuf[16];
    int is_ip = (inet_pton(AF_INET, host, ipbuf) == 1) || (inet_pton(AF_INET6, host, ipbuf) == 1);
    X509_VERIFY_PARAM *vp = SSL_get0_param(c->ssl);
    X509_VERIFY_PARAM_set_hostflags(vp, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    if (is_ip) { if (!X509_VERIFY_PARAM_set1_ip_asc(vp, host)) { snprintf(err, el, "invalid IP address"); return 0; } }
    else {
        if (!X509_VERIFY_PARAM_set1_host(vp, host, 0)) { snprintf(err, el, "invalid host name"); return 0; }
        SSL_set_tlsext_host_name(c->ssl, host);
    }
    SSL_set_connect_state(c->ssl);
    unsigned long long deadline = net_now_ms() + (unsigned long long)o->handshake_ms;
    for (;;) {
        ERR_clear_error();
        int rc = SSL_do_handshake(c->ssl);
        if (rc == 1) break;
        if (net_tls_wait(c, rc, deadline, err, el, "handshake") < 0) return 0;
    }
    return 1;
}
#endif /* KOSH_TLS */

int net_connect(const char *host, int port, const NetOpts *o, char *err, size_t el) {
    err[0] = '\0';
    if (!net_valid_host(host)) { snprintf(err, el, "invalid host name"); return -1; }
    if (port < 1 || port > 65535) { snprintf(err, el, "port must be 1-65535"); return -1; }
    int slot = -1;
    for (int i = 0; i < NET_MAX_CONNS; i++) if (!g_net[i].used) { slot = i; break; }
    if (slot < 0) { snprintf(err, el, "too many open connections (max %d)", NET_MAX_CONNS); return -1; }
    if (o->tls) {
#ifndef KOSH_TLS
        snprintf(err, el, "this Kosh build has no TLS support (rebuild with OpenSSL installed, or use a plain-text connection if you really mean to)");
        return -1;
#endif
    }
    net_sock s = net_tcp_connect(host, port, o->connect_ms, err, el);
    if (s == NET_INVALID) return -1;
    NetConn *c = &g_net[slot];
    memset(c, 0, sizeof *c);
    c->used = 1; c->gen = ++g_net_gen; c->fd = s; c->tls = o->tls;
#ifdef KOSH_TLS
    if (o->tls && !net_tls_start(c, host, o, err, el)) { net_close(slot); return -1; }
#endif
    return slot;
}

long net_recv(int slot, unsigned char *buf, size_t n, int timeout_ms) {
    if (slot < 0 || slot >= NET_MAX_CONNS || !g_net[slot].used) return -1;
    NetConn *c = &g_net[slot];
    unsigned long long deadline = net_now_ms() + (unsigned long long)(timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
#ifdef KOSH_TLS
        if (c->tls) {
            ERR_clear_error();
            int r = SSL_read(c->ssl, buf, (int)(n > 1048576 ? 1048576 : n));
            if (r > 0) return r;
            int e = SSL_get_error(c->ssl, r);
            if (e == SSL_ERROR_ZERO_RETURN) { net_seterr(c, "connection closed by the peer", NULL); return -1; }
            if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
                unsigned long long now = net_now_ms();
                if (now >= deadline) return 0;
                int pr = net_poll1(c->fd, e == SSL_ERROR_WANT_WRITE, (int)(deadline - now > 200 ? 200 : deadline - now));
                if (pr < 0) { net_seterr(c, "socket error", NULL); return -1; }
                continue;
            }
            net_seterr(c, "TLS read failed or the connection was closed", NULL);
            return -1;
        }
#endif
        {
            unsigned long long now = net_now_ms();
            int wait = now >= deadline ? 0 : (int)(deadline - now > 200 ? 200 : deadline - now);
            int pr = net_poll1(c->fd, 0, wait);
            if (pr < 0) { net_seterr(c, "socket error", NULL); return -1; }
            if (pr == 0) { if (net_now_ms() >= deadline) return 0; continue; }
            long r = (long)recv(c->fd, (char *)buf, (int)(n > 1048576 ? 1048576 : n), 0);
            if (r > 0) return r;
            if (r == 0) { net_seterr(c, "connection closed by the peer", NULL); return -1; }
            if (net_would_block()) continue;
            net_seterr(c, "connection lost", NULL);
            return -1;
        }
    }
}

int net_send_all(int slot, const unsigned char *buf, size_t n, int timeout_ms) {
    if (slot < 0 || slot >= NET_MAX_CONNS || !g_net[slot].used) return 0;
    NetConn *c = &g_net[slot];
    unsigned long long deadline = net_now_ms() + (unsigned long long)(timeout_ms < 0 ? 0 : timeout_ms);
    size_t off = 0;
    while (off < n) {
        unsigned long long now = net_now_ms();
        if (now >= deadline) { net_seterr(c, "send timed out", NULL); return 0; }
#ifdef KOSH_TLS
        if (c->tls) {
            ERR_clear_error();
            int r = SSL_write(c->ssl, buf + off, (int)((n - off) > 1048576 ? 1048576 : (n - off)));
            if (r > 0) { off += (size_t)r; continue; }
            int e = SSL_get_error(c->ssl, r);
            if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
                int pr = net_poll1(c->fd, e == SSL_ERROR_WANT_WRITE, (int)(deadline - now > 200 ? 200 : deadline - now));
                if (pr < 0) { net_seterr(c, "socket error", NULL); return 0; }
                continue;
            }
            net_seterr(c, "TLS write failed", NULL);
            return 0;
        }
#endif
        {
            int pr = net_poll1(c->fd, 1, (int)(deadline - now > 200 ? 200 : deadline - now));
            if (pr < 0) { net_seterr(c, "socket error", NULL); return 0; }
            if (pr == 0) continue;
#ifdef MSG_NOSIGNAL
            long r = (long)send(c->fd, (const char *)buf + off, (int)(n - off), MSG_NOSIGNAL);
#else
            long r = (long)send(c->fd, (const char *)buf + off, (int)(n - off), 0);
#endif
            if (r > 0) { off += (size_t)r; continue; }
            if (r < 0 && net_would_block()) continue;
            net_seterr(c, "connection lost while sending", NULL);
            return 0;
        }
    }
    return 1;
}
