/* test_net.c - socket helpers: a peer dial mid-match must never block for long */
#include <unistd.h>

#include "check.h"
#include "net.h"

static int64_t cancel_at;
static bool cancel_after(void) { return now_ms() >= cancel_at; }

int main(void)
{
    uint16_t port;
    int lfd = net_listen(0, &port);
    CHECK(lfd >= 0);

    /* a listening peer: connected */
    int fd = net_connect_ipv4(0x7f000001u, port, 1000);
    CHECK(fd >= 0);
    if (fd >= 0)
        close(fd);

    fd = net_connect_timeout("127.0.0.1", port, 1000, NULL);
    CHECK(fd >= 0);
    if (fd >= 0)
        close(fd);

    close(lfd);
    /* (No "refused" case: on WSL2 a connect to a closed localhost port is accepted by the
     * localhost relay, so it would test the host, not this code.) */

    /* an address that never answers (TEST-NET-1, RFC 5737): given up on within the timeout,
     * not after the kernel's two-minute SYN retries */
    int64_t t0 = now_ms();
    CHECK(net_connect_ipv4(0xC0000201u, 9, 300) < 0);
    CHECK(now_ms() - t0 < 800);

    t0 = now_ms();
    CHECK(net_connect_timeout("192.0.2.1", 9, 300, NULL) < 0);
    CHECK(now_ms() - t0 < 800);

    /* cancelling mid-handshake must return promptly rather than waiting for the timeout */
    t0 = now_ms();
    cancel_at = t0 + 120;
    CHECK(net_connect_timeout("192.0.2.1", 9, 5000, cancel_after) < 0);
    CHECK(now_ms() - t0 < 800);

    CHECK_DONE("test_net");
}
