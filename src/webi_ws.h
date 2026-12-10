#ifndef WEBI_WS_H
#define WEBI_WS_H
/*
 * webi_ws - WebSocket SERVER support for webi (RFC 6455), used by packages/webi_socket.
 *
 * How it fits: a route registered with ws_route() answers the HTTP upgrade request with a response map
 * carrying "ws_upgrade": "<route path>". The HTTP server loop (webi_lib.c) then calls ws_adopt(), which checks the
 * handshake and takes over the socket. While at least one WebSocket is open the server loop polls the listening
 * socket together with all WebSockets (ws_wait); with none open it behaves exactly as before (blocking accept).
 * Events reach Kosh through ONE function, ws_dispatch(event), defined in packages/webi_socket.
 *
 * Everything runs on the server's single thread: a handler that takes long delays every other client, as for HTTP.
 * Plain ws:// only (put a TLS-terminating proxy in front for wss://). Requires the VM (the normal `kosh`).
 */
#ifdef _WIN32
  #include <winsock2.h>
  typedef SOCKET ws_sock_t;
#else
  typedef int ws_sock_t;
#endif
#include "interpreter.h"
#include "vm.h"

/* `vm` is the VM* behind webi's interp pointer (NULL in the tree-walking interpreter: WebSockets are refused) */
void ws_set_vm(void *vm);
int  ws_count(void);
/* Validates the upgrade request and, if it is a proper RFC 6455 handshake, sends "101 Switching Protocols" and
 * adopts the socket. Returns 1 when adopted (the caller must NOT close fd or free anything about it), else 0 after
 * having written an HTTP error response itself (the caller then just closes fd). */
int  ws_adopt(ws_sock_t fd, const char *headers, const char *path, const char *ip, const char *route);
/* Services every open WebSocket for up to timeout_ms. Returns 1 if the listening socket is readable. */
int  ws_wait(ws_sock_t listen_fd, int timeout_ms);
void ws_register_natives(Environment *env);
void ws_register_natives_vm(VM *vm);
#endif
