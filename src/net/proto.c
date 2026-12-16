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

int proto_encode_lobby(uint8_t *out, size_t cap, const LobbyMsg *m)
{
    if (m->n > MAX_P)
        return -1;
    W w = w_init(out, cap);
    w_u8(&w, m->seats);
    w_u8(&w, m->preset);
    w_u32(&w, m->match_ticks);
    w_u8(&w, m->map);
    w_u8(&w, m->map_max);
    w_u8(&w, m->n);
    for (int k = 0; k < m->n; k++) {
        w_str(&w, m->name[k], NAME_LEN);
        w_u8(&w, m->pick[k]);
    }
    if (m->nnations > MAX_P)
        return -1;
    w_u8(&w, m->nnations);
    for (int k = 0; k < m->nnations; k++) {
        w_u8(&w, m->nation_digit[k]);
        w_str(&w, m->nation[k], NATION_LEN);
    }
    return w.err ? -1 : (int)w.len;
}

int proto_decode_lobby(const uint8_t *in, size_t len, LobbyMsg *m)
{
    R r = r_init(in, len);
    memset(m, 0, sizeof *m);
    m->seats = r_u8(&r);
    m->preset = r_u8(&r);
    m->match_ticks = r_u32(&r);
    m->map = r_u8(&r);
    m->map_max = r_u8(&r);
    m->n = r_u8(&r);
    if (m->n > MAX_P || m->seats > MAX_P)
        return -1;
    for (int k = 0; k < m->n; k++) {
        r_str(&r, m->name[k], NAME_LEN);
        m->pick[k] = r_u8(&r);
    }
    m->nnations = r_u8(&r);
    if (m->nnations > MAX_P)
        return -1;
    for (int k = 0; k < m->nnations; k++) {
        m->nation_digit[k] = r_u8(&r);
        r_str(&r, m->nation[k], NATION_LEN);
    }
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
    w_u8(&w, m->epoch);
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
    m->epoch = r_u8(&r);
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

/* ---- disconnect handling (5.7) ---- */

int proto_encode_stall(uint8_t *out, size_t cap, uint8_t peer, uint32_t tick)
{
    W w = w_init(out, cap);
    w_u8(&w, peer);
    w_u32(&w, tick);
    return w.err ? -1 : (int)w.len;
}

int proto_decode_stall(const uint8_t *in, size_t len, uint8_t *peer, uint32_t *tick)
{
    R r = r_init(in, len);
    *peer = r_u8(&r);
    *tick = r_u32(&r);
    return r_done(&r) ? 0 : -1;
}

/* ---- rejoin (P1) ---- */

int proto_encode_rejoin(uint8_t *out, size_t cap, const RejoinMsg *m)
{
    W w = w_init(out, cap);
    w_u8(&w, m->peer);
    w_u32(&w, m->from_tick);
    w_u32(&w, m->ip);
    w_u16(&w, m->port);
    w_u32(&w, m->now_tick);
    return w.err ? -1 : (int)w.len;
}

int proto_decode_rejoin(const uint8_t *in, size_t len, RejoinMsg *m)
{
    R r = r_init(in, len);
    m->peer = r_u8(&r);
    m->from_tick = r_u32(&r);
    m->ip = r_u32(&r);
    m->port = r_u16(&r);
    m->now_tick = r_u32(&r);
    return r_done(&r) ? 0 : -1;
}

int proto_encode_log_rec(uint8_t *out, size_t cap, uint32_t tick, uint8_t player, const uint8_t *payload,
                         uint16_t len)
{
    W w = w_init(out, cap);
    w_u32(&w, tick);
    w_u8(&w, player);
    w_u16(&w, len);
    w_bytes(&w, payload, len);
    return w.err ? -1 : (int)w.len;
}

int proto_decode_log_rec(const uint8_t *in, size_t len, uint32_t *tick, uint8_t *player, const uint8_t **payload,
                         uint16_t *plen)
{
    R r = r_init(in, len);
    *tick = r_u32(&r);
    *player = r_u8(&r);
    *plen = r_u16(&r);
    if (r.err || r.pos + *plen > len)
        return -1;
    *payload = in + r.pos;
    return (int)(r.pos + *plen);
}

size_t proto_log_chunk(const uint8_t *recs, size_t len, size_t off, size_t cap)
{
    size_t end = off;
    while (end < len) {
        uint32_t tick;
        uint8_t player;
        const uint8_t *payload;
        uint16_t plen;
        int used = proto_decode_log_rec(recs + end, len - end, &tick, &player, &payload, &plen);
        if (used < 0 || end + (size_t)used - off > cap)
            break;
        end += (size_t)used;
    }
    return end;
}

static int encode_batch(uint8_t *out, size_t cap, const CmdBatch *b, int with_from)
{
    W w = w_init(out, cap);
    if (b->n > MAX_HELD || b->peer >= MAX_P)
        return -1;
    w_u8(&w, b->peer);
    if (with_from)
        w_u32(&w, b->from_tick);
    w_u8(&w, b->n);
    for (int i = 0; i < b->n && !w.err; i++) {
        if (w.len + 2 > w.cap)
            return -1;
        size_t at = w.len;
        w.len += 2; /* length prefix, filled in below */
        int len = proto_encode_tick(w.p + w.len, w.cap - w.len, b->rec[i].tick, b->rec[i].cmd, b->rec[i].ncmd);
        if (len < 0)
            return -1;
        w.p[at] = (uint8_t)(len >> 8);
        w.p[at + 1] = (uint8_t)len;
        w.len += (size_t)len;
    }
    return w.err ? -1 : (int)w.len;
}

static int decode_batch(const uint8_t *in, size_t len, CmdBatch *b, int with_from)
{
    R r = r_init(in, len);
    b->peer = r_u8(&r);
    b->from_tick = with_from ? r_u32(&r) : 0;
    b->n = r_u8(&r);
    if (r.err || b->peer >= MAX_P || b->n > MAX_HELD)
        return -1;
    for (int i = 0; i < b->n; i++) {
        uint16_t rl = r_u16(&r);
        if (r.err || r.pos + rl > r.len)
            return -1;
        if (proto_decode_tick(r.p + r.pos, rl, &b->rec[i].tick, b->rec[i].cmd, &b->rec[i].ncmd, MAX_CMDS) < 0)
            return -1;
        r.pos += rl;
    }
    return r_done(&r) ? 0 : -1;
}

int proto_encode_inventory(uint8_t *out, size_t cap, const CmdBatch *b) { return encode_batch(out, cap, b, 0); }
int proto_decode_inventory(const uint8_t *in, size_t len, CmdBatch *b) { return decode_batch(in, len, b, 0); }
int proto_encode_offline(uint8_t *out, size_t cap, const CmdBatch *b) { return encode_batch(out, cap, b, 1); }
int proto_decode_offline(const uint8_t *in, size_t len, CmdBatch *b) { return decode_batch(in, len, b, 1); }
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

int proto_encode_intel(uint8_t *out, size_t cap, uint8_t type, const IntelMsg *m)
{
    W w = w_init(out, cap);
    switch (type) {
    case MSG_FILE_TAKEN: w_u32(&w, m->tick); w_u8(&w, m->a); break;
    case MSG_CARD_KIND: w_u8(&w, m->kind); break;
    case MSG_CARD_USE: w_u8(&w, m->kind); w_u32(&w, m->tick); w_u8(&w, m->a); w_u8(&w, m->b); break;
    case MSG_WATCH_NOTICE: w_u32(&w, m->tick); w_u32(&w, m->until); w_u64(&w, m->regions); w_u8(&w, m->role); break;
    case MSG_DEST_DELIVER: w_u16(&w, m->id); w_u8(&w, m->dest); w_bytes(&w, m->nonce, NONCE_LEN); break;
    case MSG_WATCH_RESULT:
        w_u8(&w, m->a); w_u8(&w, m->b); w_u16(&w, m->count); w_u16(&w, m->id); w_u8(&w, m->dest);
        break;
    case MSG_TAP_BEGIN: w_u8(&w, m->a); w_u8(&w, m->b); w_u32(&w, m->until); w_u8(&w, m->role); break;
    case MSG_NOISE: w_u8(&w, m->a); break;
    default: return -1;
    }
    return w.err ? -1 : (int)w.len;
}

int proto_decode_intel(const uint8_t *in, size_t len, uint8_t type, IntelMsg *m)
{
    R r = r_init(in, len);
    memset(m, 0, sizeof *m);
    switch (type) {
    case MSG_FILE_TAKEN: m->tick = r_u32(&r); m->a = r_u8(&r); break;
    case MSG_CARD_KIND: m->kind = r_u8(&r); break;
    case MSG_CARD_USE: m->kind = r_u8(&r); m->tick = r_u32(&r); m->a = r_u8(&r); m->b = r_u8(&r); break;
    case MSG_WATCH_NOTICE: m->tick = r_u32(&r); m->until = r_u32(&r); m->regions = r_u64(&r); m->role = r_u8(&r); break;
    case MSG_DEST_DELIVER: m->id = r_u16(&r); m->dest = r_u8(&r); r_bytes(&r, m->nonce, NONCE_LEN); break;
    case MSG_WATCH_RESULT:
        m->a = r_u8(&r); m->b = r_u8(&r); m->count = r_u16(&r); m->id = r_u16(&r); m->dest = r_u8(&r);
        break;
    case MSG_TAP_BEGIN: m->a = r_u8(&r); m->b = r_u8(&r); m->until = r_u32(&r); m->role = r_u8(&r); break;
    case MSG_NOISE: m->a = r_u8(&r); break;
    default: return -1;
    }
    if (type == MSG_CARD_KIND || type == MSG_CARD_USE)
        if (m->kind != CARD_WATCH && m->kind != CARD_TAP)
            return -1;
    return r_done(&r) ? 0 : -1;
}

int proto_encode_tap_text(uint8_t *out, size_t cap, uint8_t a, uint8_t b, const char *text)
{
    if (cap < 2)
        return -1;
    out[0] = a;
    out[1] = b;
    int n = proto_encode_line(out + 2, cap - 2, text);
    return n < 0 ? -1 : n + 2;
}

int proto_decode_tap_text(const uint8_t *in, size_t len, uint8_t *a, uint8_t *b, char *text, size_t cap)
{
    if (len < 2)
        return -1;
    *a = in[0];
    *b = in[1];
    return proto_decode_line(in + 2, len - 2, text, cap);
}
