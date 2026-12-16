#include "net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "frame.h"

int net_listen(uint16_t port, uint16_t *bound)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(fd, 16) < 0) {
        close(fd);
        return -1;
    }
    socklen_t len = sizeof a;
    if (bound && getsockname(fd, (struct sockaddr *)&a, &len) == 0)
        *bound = ntohs(a.sin_port);
    return fd;
}

static int connect_addr_timeout(int family, int socktype, int protocol, const struct sockaddr *addr, socklen_t addrlen,
                                int timeout_ms, bool (*cancel)(void))
{
    if (cancel && cancel())
        return -1;
    int fd = socket(family, socktype, protocol);
    if (fd < 0)
        return -1;
    int flags = fcntl(fd, F_GETFL, 0);
    int ok = flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
    if (ok && connect(fd, addr, addrlen) < 0) {
        ok = errno == EINPROGRESS;
        if (ok) { /* wait for the handshake, polling cancel so quitting never stalls */
            int64_t deadline = now_ms() + (timeout_ms > 0 ? timeout_ms : 5000);
            ok = 0;
            for (;;) {
                if (cancel && cancel())
                    break;
                int64_t rem = deadline - now_ms();
                if (rem <= 0)
                    break;
                int64_t slice = cancel && rem > 100 ? 100 : rem;
                fd_set ws;
                FD_ZERO(&ws);
                FD_SET(fd, &ws);
                struct timeval tv = {(time_t)(slice / 1000), (suseconds_t)((slice % 1000) * 1000)};
                int r = select(fd + 1, NULL, &ws, NULL, &tv);
                if (r < 0) {
                    if (errno == EINTR)
                        continue;
                    break;
                }
                if (r == 0)
                    continue;
                int err = 0;
                socklen_t len = sizeof err;
                ok = getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0;
                break;
            }
        }
    }
    if (!ok || fcntl(fd, F_SETFL, flags) < 0) {
        close(fd);
        return -1;
    }
    net_set_nodelay(fd);
    return fd;
}

int net_connect_timeout(const char *host, uint16_t port, int timeout_ms, bool (*cancel)(void))
{
    if (cancel && cancel())
        return -1;
    struct addrinfo hints, *res;
    char portstr[8];
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(portstr, sizeof portstr, "%u", (unsigned)port);
    if (getaddrinfo(host, portstr, &hints, &res) != 0)
        return -1;
    int64_t deadline = now_ms() + (timeout_ms > 0 ? timeout_ms : 5000);
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        if (cancel && cancel())
            break;
        int64_t rem = deadline - now_ms();
        if (rem <= 0)
            break;
        fd = connect_addr_timeout(ai->ai_family, ai->ai_socktype, ai->ai_protocol, ai->ai_addr, ai->ai_addrlen,
                                  (int)rem, cancel);
        if (fd >= 0)
            break;
    }
    freeaddrinfo(res);
    return fd;
}

int net_connect(const char *host, uint16_t port) { return net_connect_timeout(host, port, 5000, NULL); }

int net_connect_ipv4(uint32_t ip, uint16_t port, int timeout_ms)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(ip);
    a.sin_port = htons(port);
    return connect_addr_timeout(AF_INET, SOCK_STREAM, 0, (const struct sockaddr *)&a, sizeof a, timeout_ms, NULL);
}

uint32_t net_peer_ipv4(int fd)
{
    struct sockaddr_in a;
    socklen_t len = sizeof a;
    if (getpeername(fd, (struct sockaddr *)&a, &len) < 0 || a.sin_family != AF_INET)
        return 0;
    return ntohl(a.sin_addr.s_addr);
}

uint32_t net_local_ipv4(int fd)
{
    struct sockaddr_in a;
    socklen_t len = sizeof a;
    if (getsockname(fd, (struct sockaddr *)&a, &len) < 0 || a.sin_family != AF_INET)
        return 0;
    return ntohl(a.sin_addr.s_addr);
}

int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void sleep_ms(int64_t ms)
{
    if (ms <= 0)
        return;
    struct timespec ts = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
        ;
}
