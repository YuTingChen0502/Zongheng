#include "proto.h"

#include <string.h>

#include "buf.h"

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
    W w = w_init(out, cap);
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
    R r = r_init(in, len);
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

static void w_str(W *w, const char *s, size_t max)
{
    size_t n = strnlen(s, max);
    w_u8(w, (uint8_t)n);
    w_bytes(w, s, n);
}

static void r_str(R *r, char *s, size_t max)
{
    size_t n = r_u8(r);
    if (n > max) {
        r->err = 1;
        n = 0;
    }
    r_bytes(r, s, n);
    s[n] = '\0';
}

int proto_encode_join(uint8_t *out, size_t cap, const JoinMsg *m)
{
    W w = w_init(out, cap);
    w_u16(&w, m->version);
    w_str(&w, m->name, NAME_LEN);
    w_u16(&w, m->listen_port);
    return w.err ? -1 : (int)w.len;
}

int proto_decode_join(const uint8_t *in, size_t len, JoinMsg *m)
{
    R r = r_init(in, len);
    memset(m, 0, sizeof *m);
    m->version = r_u16(&r);
    r_str(&r, m->name, NAME_LEN);
    m->listen_port = r_u16(&r);
    return r_done(&r) ? 0 : -1;
}

int proto_encode_setup(uint8_t *out, size_t cap, const SetupMsg *m)
{
    W w = w_init(out, cap);
    if (m->nplayers < 1 || m->nplayers > MAX_P || m->map_len > MAP_TEXT_MAX)
        return -1;
    w_u8(&w, m->you);
    w_u8(&w, m->nplayers);
    w_u8(&w, m->preset);
    w_u32(&w, m->match_ticks);
    w_u64(&w, m->seed);
    for (int i = 0; i < m->nplayers; i++) {
        w_u32(&w, m->ip[i]);
        w_u16(&w, m->port[i]);
        w_str(&w, m->name[i], NAME_LEN);
    }
    w_u16(&w, m->map_len);
    w_bytes(&w, m->map_text, m->map_len);
    return w.err ? -1 : (int)w.len;
}

int proto_decode_setup(const uint8_t *in, size_t len, SetupMsg *m)
{
    R r = r_init(in, len);
    memset(m, 0, sizeof *m);
    m->you = r_u8(&r);
    m->nplayers = r_u8(&r);
    m->preset = r_u8(&r);
    if (m->nplayers < 1 || m->nplayers > MAX_P || m->you >= m->nplayers || m->preset > PRESET_STANDARD)
        return -1;
    m->match_ticks = r_u32(&r);
    m->seed = r_u64(&r);
    for (int i = 0; i < m->nplayers; i++) {
        m->ip[i] = r_u32(&r);
        m->port[i] = r_u16(&r);
        r_str(&r, m->name[i], NAME_LEN);
    }
    m->map_len = r_u16(&r);
    if (m->map_len > MAP_TEXT_MAX)
        return -1;
    r_bytes(&r, m->map_text, m->map_len);
    m->map_text[m->map_len] = '\0';
    return r_done(&r) ? 0 : -1;
}

int proto_encode_tick_fp(uint8_t *out, size_t cap, uint32_t tick, uint64_t fp)
{
    W w = w_init(out, cap);
    w_u32(&w, tick);
    w_u64(&w, fp);
    return w.err ? -1 : (int)w.len;
}

int proto_decode_tick_fp(const uint8_t *in, size_t len, uint32_t *tick, uint64_t *fp)
{
    R r = r_init(in, len);
    *tick = r_u32(&r);
    *fp = r_u64(&r);
    return r_done(&r) ? 0 : -1;
}

int proto_encode_line(uint8_t *out, size_t cap, const char *text)
{
    W w = w_init(out, cap);
    size_t n = strnlen(text, LINE_TEXT_MAX);
    w_u8(&w, (uint8_t)n);
    w_bytes(&w, text, n);
    return w.err ? -1 : (int)w.len;
}

int proto_decode_line(const uint8_t *in, size_t len, char *text, size_t cap)
{
    R r = r_init(in, len);
    size_t n = r_u8(&r);
    if (n > LINE_TEXT_MAX || n + 1 > cap)
        return -1;
    r_bytes(&r, text, n);
    text[n] = '\0';
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)text[i] < 0x20)
            text[i] = ' '; /* no control characters on anyone's screen */
    return r_done(&r) ? 0 : -1;
}
