#ifndef NET_LIB_H
#define NET_LIB_H
/*
 * net_lib - TCP and TLS client connections for Kosh's own protocol code (MQTT, WebSocket).
 *
 * A connection is a slot in a fixed table (64 slots). Everything is deadline based: no call can block
 * longer than the timeout it is given. TLS (OpenSSL, only if the build has it: -DKOSH_TLS) always
 *   - requires TLS 1.2 or newer,
 *   - verifies the certificate chain AND that the certificate matches the host name (or IP) we dialled,
 *   - uses the system trust store (Windows: the ROOT store), or ONLY the CA file the caller passes,
 *   - has no switch to turn verification off.
 * A build without TLS refuses every TLS connection with a clear message (it never silently falls
 * back to plain text).
 */
#include <stddef.h>

typedef struct NetOpts {
    int tls;                 /* 1: TLS from the first byte (e.g. MQTT on 8883) */
    const char *ca_cert;     /* CA bundle file (PEM) used INSTEAD of the system store; NULL = system store */
    int connect_ms;          /* TCP connect timeout */
    int handshake_ms;        /* TLS handshake timeout */
} NetOpts;

#define NET_MAX_CONNS 64

/* returns a slot (0..63) or -1 with a message in err */
int  net_connect(const char *host, int port, const NetOpts *o, char *err, size_t el);
/* >0 bytes read, 0 = nothing within timeout_ms, -1 = closed or failed (see net_error) */
long net_recv(int slot, unsigned char *buf, size_t n, int timeout_ms);
/* 1 if all n bytes were written within timeout_ms, else 0 (see net_error) */
int  net_send_all(int slot, const unsigned char *buf, size_t n, int timeout_ms);
void net_close(int slot);
/* slot validity: generation numbers stop a stale handle from reaching a reused slot */
int  net_alive(int slot, unsigned gen);
unsigned net_gen(int slot);
const char *net_error(int slot);
int  net_is_tls(int slot);
/* NULL when this build has no TLS, otherwise the library version string */
const char *net_tls_version(void);
unsigned long long net_now_ms(void);
int  net_valid_host(const char *host);
#endif
