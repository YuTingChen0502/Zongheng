/* net.h - small socket and clock helpers shared by server and client. */
#ifndef ZH_NET_H
#define ZH_NET_H

#include <stdint.h>

/* Listen on all interfaces. port 0 lets the OS pick; the real port goes to *bound. */
int net_listen(uint16_t port, uint16_t *bound);
/* Blocking TCP connect to host:port (host may be a name or dotted IPv4). Sets TCP_NODELAY. */
int net_connect(const char *host, uint16_t port);
int net_connect_ipv4(uint32_t ip_host_order, uint16_t port);
/* IPv4 address of the remote end, host byte order (0 if not IPv4). */
uint32_t net_peer_ipv4(int fd);

int64_t now_ms(void);     /* monotonic clock */
void sleep_ms(int64_t ms);

#endif
