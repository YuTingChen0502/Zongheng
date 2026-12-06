/* frame.h - message framing (design doc 5.1)
 *
 * Every message = type (1 byte) + payload length (2 bytes, network order) + payload.
 * TCP is a byte stream: one read() may return half a message or several.
 * FrameReader buffers incoming bytes and only hands out complete messages,
 * which is the partial read/write problem from the course slides (p.25).
 */
#ifndef ZH_FRAME_H
#define ZH_FRAME_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define FRAME_HDR 3
#define FRAME_MAX_PAYLOAD 65535

/* Send one whole message (handles partial writes and EINTR).
 * If several threads write the same fd, the caller must hold a lock.
 * Returns 0 on success, -1 on error (errno preserved). */
int frame_send(int fd, uint8_t type, const void *payload, uint16_t len);

typedef struct {
    uint8_t buf[FRAME_HDR + FRAME_MAX_PAYLOAD];
    size_t len; /* valid bytes in buf */
    size_t off; /* bytes already handed out */
} FrameReader;

void frame_reader_init(FrameReader *r);

/* Do one read() from fd and append to the buffer.
 * Returns bytes read; 0 = peer closed; -1 = error (including EAGAIN, check errno).
 * Drain complete messages with frame_reader_next before calling again. */
ssize_t frame_reader_fill(FrameReader *r, int fd);

/* Append bytes already in memory (tests, non-socket sources).
 * Returns bytes accepted (may be < n when the buffer is full). */
size_t frame_reader_feed(FrameReader *r, const void *data, size_t n);

/* Pop the next complete message. Returns 1 and points *payload into the
 * internal buffer (valid until the next fill/feed); returns 0 if incomplete. */
int frame_reader_next(FrameReader *r, uint8_t *type, const uint8_t **payload, uint16_t *len);

/* Disable Nagle so small per-tick packets go out immediately (required at 0.25 s ticks). */
int net_set_nodelay(int fd);

#endif
