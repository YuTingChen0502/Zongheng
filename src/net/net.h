/* net.h - small socket and clock helpers shared by server and client. */
#ifndef ZH_NET_H
#define ZH_NET_H

#include <stdbool.h>
#include <stdint.h>

/* Listen on all interfaces. port 0 lets the OS pick; the real port goes to *bound. */
int net_listen(uint16_t port, uint16_t *bound);
/* TCP connect to host:port (host may be a name or dotted IPv4). Sets TCP_NODELAY. */
int net_connect(const char *host, uint16_t port);
/* TCP connect to host:port with a timeout in ms (<= 0 uses a default). If cancel is non-NULL and
 * returns true while waiting, the attempt aborts promptly. Returns a blocking socket with
 * TCP_NODELAY, or -1. */
int net_connect_timeout(const char *host, uint16_t port, int timeout_ms, bool (*cancel)(void));
/* TCP connect to a peer, giving up after timeout_ms (a dead address must not block the caller
 * for the kernel's minutes of SYN retries). Returns a blocking socket with TCP_NODELAY, or -1. */
int net_connect_ipv4(uint32_t ip_host_order, uint16_t port, int timeout_ms);
/* IPv4 address of the remote end, host byte order (0 if not IPv4). */
uint32_t net_peer_ipv4(int fd);
/* IPv4 address of our own end of a connected socket, host byte order (0 if not IPv4): the address
 * the other side reached us on. */
uint32_t net_local_ipv4(int fd);

int64_t now_ms(void);     /* monotonic clock */
void sleep_ms(int64_t ms);

#endif
