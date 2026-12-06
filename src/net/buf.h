/* buf.h - bounds-checked big-endian writer/reader for message payloads.
 * Any overflow sets err instead of writing/reading out of bounds; check it once at the end. */
#ifndef ZH_BUF_H
#define ZH_BUF_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct { uint8_t *p; size_t cap, len; int err; } W;
typedef struct { const uint8_t *p; size_t len, pos; int err; } R;

static inline W w_init(uint8_t *p, size_t cap) { W w = {p, cap, 0, 0}; return w; }
static inline R r_init(const uint8_t *p, size_t len) { R r = {p, len, 0, 0}; return r; }

static inline void w_u8(W *w, uint8_t v)
{
    if (w->len + 1 > w->cap) { w->err = 1; return; }
    w->p[w->len++] = v;
}
static inline void w_u16(W *w, uint16_t v) { w_u8(w, (uint8_t)(v >> 8)); w_u8(w, (uint8_t)v); }
static inline void w_u32(W *w, uint32_t v) { w_u16(w, (uint16_t)(v >> 16)); w_u16(w, (uint16_t)v); }
static inline void w_u64(W *w, uint64_t v) { w_u32(w, (uint32_t)(v >> 32)); w_u32(w, (uint32_t)v); }
static inline void w_bytes(W *w, const void *b, size_t n)
{
    if (w->len + n > w->cap) { w->err = 1; return; }
    if (n)
        memcpy(w->p + w->len, b, n);
    w->len += n;
}

static inline uint8_t r_u8(R *r)
{
    if (r->pos + 1 > r->len) { r->err = 1; return 0; }
    return r->p[r->pos++];
}
static inline uint16_t r_u16(R *r) { uint16_t hi = r_u8(r); return (uint16_t)((hi << 8) | r_u8(r)); }
static inline uint32_t r_u32(R *r) { uint32_t hi = r_u16(r); return (hi << 16) | r_u16(r); }
static inline uint64_t r_u64(R *r) { uint64_t hi = r_u32(r); return (hi << 32) | r_u32(r); }
static inline void r_bytes(R *r, void *b, size_t n)
{
    if (r->pos + n > r->len) { r->err = 1; memset(b, 0, n); return; }
    if (n)
        memcpy(b, r->p + r->pos, n);
    r->pos += n;
}
/* true if everything was read exactly, with no error and no trailing bytes */
static inline int r_done(const R *r) { return !r->err && r->pos == r->len; }

#endif
