#include "frame.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 /* not on macOS: every main() must call signal(SIGPIPE, SIG_IGN) */
#endif

static int send_all(int fd, const uint8_t *p, size_t n)
{
    while (n > 0) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        p += (size_t)w;
        n -= (size_t)w;
    }
    return 0;
}

int frame_send(int fd, uint8_t type, const void *payload, uint16_t len)
{
    uint8_t small[FRAME_HDR + 1024];
    uint8_t hdr[FRAME_HDR] = {type, (uint8_t)(len >> 8), (uint8_t)(len & 0xff)};

    if (len > 0 && payload == NULL) {
        errno = EINVAL;
        return -1;
    }
    /* small messages (all tick commands) go out in a single send / TCP segment */
    if (len <= sizeof small - FRAME_HDR) {
        memcpy(small, hdr, FRAME_HDR);
        if (len > 0)
            memcpy(small + FRAME_HDR, payload, len);
        return send_all(fd, small, FRAME_HDR + (size_t)len);
    }
    if (send_all(fd, hdr, FRAME_HDR) < 0)
        return -1;
    return send_all(fd, payload, len);
}

void frame_reader_init(FrameReader *r)
{
    r->len = 0;
    r->off = 0;
}

static void compact(FrameReader *r)
{
    if (r->off == 0)
        return;
    memmove(r->buf, r->buf + r->off, r->len - r->off);
    r->len -= r->off;
    r->off = 0;
}

ssize_t frame_reader_fill(FrameReader *r, int fd)
{
    compact(r);
    size_t room = sizeof r->buf - r->len;
    if (room == 0) {
        errno = ENOBUFS; /* caller did not drain complete messages first */
        return -1;
    }
    for (;;) {
        ssize_t n = read(fd, r->buf + r->len, room);
        if (n < 0 && errno == EINTR)
            continue;
        if (n > 0)
            r->len += (size_t)n;
        return n;
    }
}

size_t frame_reader_feed(FrameReader *r, const void *data, size_t n)
{
    compact(r);
    size_t room = sizeof r->buf - r->len;
    if (n > room)
        n = room;
    memcpy(r->buf + r->len, data, n);
    r->len += n;
    return n;
}

int frame_reader_next(FrameReader *r, uint8_t *type, const uint8_t **payload, uint16_t *len)
{
    size_t avail = r->len - r->off;
    if (avail < FRAME_HDR)
        return 0;
    const uint8_t *h = r->buf + r->off;
    uint16_t plen = (uint16_t)((h[1] << 8) | h[2]);
    if (avail < FRAME_HDR + (size_t)plen)
        return 0;
    *type = h[0];
    *len = plen;
    *payload = h + FRAME_HDR;
    r->off += FRAME_HDR + (size_t)plen;
    return 1;
}

int net_set_nodelay(int fd)
{
    int one = 1;
    return setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
}
