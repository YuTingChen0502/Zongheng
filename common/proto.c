#include "proto.h"

#include <string.h>

typedef struct { uint8_t *p; size_t cap, len; int err; } W;
typedef struct { const uint8_t *p; size_t len, pos; int err; } R;

static void w_u8(W *w, uint8_t v)
{
    if (w->len + 1 > w->cap) { w->err = 1; return; }
    w->p[w->len++] = v;
}
static void w_u16(W *w, uint16_t v) { w_u8(w, (uint8_t)(v >> 8)); w_u8(w, (uint8_t)v); }
static void w_u32(W *w, uint32_t v) { w_u16(w, (uint16_t)(v >> 16)); w_u16(w, (uint16_t)v); }
static void w_bytes(W *w, const uint8_t *b, size_t n)
{
    if (w->len + n > w->cap) { w->err = 1; return; }
    memcpy(w->p + w->len, b, n);
    w->len += n;
}

static uint8_t r_u8(R *r)
{
    if (r->pos + 1 > r->len) { r->err = 1; return 0; }
    return r->p[r->pos++];
}
static uint16_t r_u16(R *r) { uint16_t hi = r_u8(r); return (uint16_t)((hi << 8) | r_u8(r)); }
static uint32_t r_u32(R *r) { uint32_t hi = r_u16(r); return (hi << 16) | r_u16(r); }
static void r_bytes(R *r, uint8_t *b, size_t n)
{
    if (r->pos + n > r->len) { r->err = 1; memset(b, 0, n); return; }
    memcpy(b, r->p + r->pos, n);
    r->pos += n;
}

static int encode_cmd(W *w, const Cmd *c)
{
    w_u8(w, c->op);
    switch (c->op) {
    case CMD_DEPART:
        w_u8(w, c->u.depart.from);
        w_u16(w, c->u.depart.count);
        w_u16(w, c->u.depart.depart_id);
        w_bytes(w, c->u.depart.commit, COMMIT_LEN);
        break;
    case CMD_REVEAL:
        w_u16(w, c->u.reveal.depart_id);
        w_u8(w, c->u.reveal.dest);
        w_bytes(w, c->u.reveal.nonce, NONCE_LEN);
        break;
    case CMD_JOIN:
        w_u8(w, c->u.join.leader);
        w_u8(w, c->u.join.region);
        break;
    case CMD_ALLOW:
        w_u8(w, c->u.allow.add);
        w_u8(w, c->u.allow.player);
        break;
    case CMD_FIRE:
        w_u8(w, c->u.fire.region);
        break;
    case CMD_LINE:
        w_u8(w, c->u.line.open);
        w_u8(w, c->u.line.peer);
        break;
    case CMD_DEFECT:
    case CMD_CARD:
        break;
    default:
        return -1;
    }
    return 0;
}

static int decode_cmd(R *r, Cmd *c)
{
    memset(c, 0, sizeof *c);
    c->op = r_u8(r);
    switch (c->op) {
    case CMD_DEPART:
        c->u.depart.from = r_u8(r);
        c->u.depart.count = r_u16(r);
        c->u.depart.depart_id = r_u16(r);
        r_bytes(r, c->u.depart.commit, COMMIT_LEN);
        break;
    case CMD_REVEAL:
        c->u.reveal.depart_id = r_u16(r);
        c->u.reveal.dest = r_u8(r);
        r_bytes(r, c->u.reveal.nonce, NONCE_LEN);
        break;
    case CMD_JOIN:
        c->u.join.leader = r_u8(r);
        c->u.join.region = r_u8(r);
        break;
    case CMD_ALLOW:
        c->u.allow.add = r_u8(r);
        c->u.allow.player = r_u8(r);
        if (c->u.allow.add > 1)
            return -1;
        break;
    case CMD_FIRE:
        c->u.fire.region = r_u8(r);
        break;
    case CMD_LINE:
        c->u.line.open = r_u8(r);
        c->u.line.peer = r_u8(r);
        if (c->u.line.open > 1)
            return -1;
        break;
    case CMD_DEFECT:
    case CMD_CARD:
        break;
    default:
        return -1;
    }
    return r->err ? -1 : 0;
}

int proto_encode_tick(uint8_t *out, size_t cap, uint32_t tick, const Cmd *cmds, uint8_t n)
{
    W w = {out, cap, 0, 0};
    if (n > MAX_CMDS)
        return -1;
    w_u32(&w, tick);
    w_u8(&w, n);
    for (uint8_t i = 0; i < n; i++)
        if (encode_cmd(&w, &cmds[i]) < 0)
            return -1;
    return w.err ? -1 : (int)w.len;
}

int proto_decode_tick(const uint8_t *in, size_t len, uint32_t *tick, Cmd *cmds, uint8_t *n, uint8_t max)
{
    R r = {in, len, 0, 0};
    uint32_t t = r_u32(&r);
    uint8_t cnt = r_u8(&r);
    if (r.err || cnt > max || cnt > MAX_CMDS)
        return -1;
    for (uint8_t i = 0; i < cnt; i++)
        if (decode_cmd(&r, &cmds[i]) < 0)
            return -1;
    if (r.pos != r.len)
        return -1;
    *tick = t;
    *n = cnt;
    return 0;
}
