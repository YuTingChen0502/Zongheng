/* intel.c - intel cards on the client side: use, watch, tap (R6.6, 5.5) */
#include "client.h"

/* ---------- intel cards (R6.6, 5.5) ---------- */

static const char *card_name(int kind) { return kind == CARD_WATCH ? "斥候" : kind == CARD_TAP ? "細作" : "?"; }

static void send_intel(uint8_t type, const IntelMsg *m)
{
    uint8_t buf[64];
    int len = proto_encode_intel(buf, sizeof buf, type, m);
    if (len > 0)
        send_server(type, buf, (uint16_t)len);
}

/* Queue a card use: CMD_CARD goes in the tick (kind hidden), the kind and target go to the
 * server privately once we know the tick it executes on. Caller holds G.mx. */
bool queue_card(int kind, int a, int b)
{
    int at = -1;
    for (int i = 0; i < G.nhand && at < 0; i++)
        if (G.hand[i] == kind)
            at = i;
    if (at < 0 || G.state != C_RUNNING || G.nqueue >= MAX_CMDS - 4 || G.ncard_q >= G.world.hand_count[G.me])
        return false;
    memmove(&G.hand[at], &G.hand[at + 1], (size_t)(G.nhand - at - 1));
    G.nhand--;
    Cmd *c = &G.queue[G.nqueue++];
    memset(c, 0, sizeof *c);
    c->op = CMD_CARD;
    G.card_q[G.ncard_q][0] = (uint8_t)kind;
    G.card_q[G.ncard_q][1] = (uint8_t)a;
    G.card_q[G.ncard_q][2] = (uint8_t)b;
    G.ncard_q++;
    return true;
}

/* The first queued card use leaves in the tick that executes at `exec`. Caller holds G.mx. */
void card_sent(int32_t exec)
{
    IntelMsg m;
    memset(&m, 0, sizeof m);
    m.kind = G.card_q[0][0];
    m.a = G.card_q[0][1];
    m.b = G.card_q[0][2];
    m.tick = (uint32_t)exec;
    send_intel(MSG_CARD_USE, &m);
    if (m.kind == CARD_WATCH) { /* R6.6: we see the region and its neighbours ourselves */
        uint64_t regions = 1ULL << m.a;
        for (int i = 0; i < G.map.nadj[m.a]; i++)
            regions |= 1ULL << G.map.adj[m.a][i];
        int slot = 0;
        for (int i = 0; i < 4; i++)
            if (G.mywatch[i].until < G.mywatch[slot].until)
                slot = i;
        G.mywatch[slot].regions = regions;
        G.mywatch[slot].until = exec + G.params.watch_ticks;
    }
    G.stat_cards++;
    memmove(G.card_q[0], G.card_q[1], sizeof G.card_q[0] * (size_t)(G.ncard_q - 1));
    G.ncard_q--;
}

/* Regions our own watches show at tick t (R6.6). */
uint64_t watched_at(int32_t t)
{
    uint64_t r = 0;
    for (int i = 0; i < 4; i++)
        if (G.mywatch[i].until > t)
            r |= G.mywatch[i].regions;
    return r;
}

void apply_watch(View *v, int32_t t)
{
    uint64_t r = watched_at(t);
    for (int i = 0; i < G.map.n; i++)
        if (r >> i & 1)
            v->visible[i] = true;
}

/* After tick t: claim cards from castles we just captured, and hand the server the destination
 * of any of our marches that left a watched region during its window and is still on the way (5.5). */
void intel_after_step(int32_t t, const Events *ev)
{
    for (int i = 0; i < ev->n; i++)
        if (ev->ev[i].type == EV_CAPTURE && ev->ev[i].a == G.me && ev->ev[i].value == 1) {
            IntelMsg m;
            memset(&m, 0, sizeof m);
            m.tick = (uint32_t)t;
            m.a = (uint8_t)ev->ev[i].region;
            send_intel(MSG_FILE_TAKEN, &m);
        }
    for (int i = 0; i < MAX_MARCH; i++) {
        if (!G.reveal[i].used || G.reveal[i].reveal_tick < 0 || G.reveal[i].delivered)
            continue;
        int32_t left = G.reveal[i].reveal_tick - G.params.march_ticks;
        if (left > t)
            continue;
        for (int j = 0; j < 16; j++)
            if (G.notice[j].until > left && G.notice[j].from <= left && (G.notice[j].regions >> G.reveal[i].from & 1)) {
                IntelMsg m;
                memset(&m, 0, sizeof m);
                m.id = G.reveal[i].id;
                m.dest = G.reveal[i].dest;
                memcpy(m.nonce, G.reveal[i].nonce, NONCE_LEN);
                send_intel(MSG_DEST_DELIVER, &m);
                G.reveal[i].delivered = true;
                break;
            }
    }
}


/* Server messages about cards. Caller holds G.mx. */
void on_intel(uint8_t type, const uint8_t *p, uint16_t len)
{
    char line[UI_LOG_LEN], rn[REGION_NAME_LEN], rd[REGION_NAME_LEN];
    if (G.state != C_RUNNING) {
        anomaly("server", type);
        return;
    }
    if (type == MSG_TAP_CONTENT) {
        uint8_t a, b;
        char text[LINE_TEXT_MAX + 1];
        if (proto_decode_tap_text(p, len, &a, &b, text, sizeof text) < 0 || a >= G.n || b >= G.n)
            return;
        snprintf(line, sizeof line, "[細作] %s→%s：%s", pn(a), pn(b), text);
        log_line(TONE_LINE, line);
        G.stat_intel++;
        return;
    }
    IntelMsg m;
    if (proto_decode_intel(p, len, type, &m) < 0) {
        anomaly("server", type);
        return;
    }
    switch (type) {
    case MSG_CARD_KIND:
        if (G.nhand < 8)
            G.hand[G.nhand++] = m.kind;
        snprintf(line, sizeof line, "拿到情報卡：%s", card_name(m.kind));
        log_line(TONE_GOOD, line);
        break;
    case MSG_WATCH_NOTICE: {
        if (m.role == 1) { /* our own watch, from before we dropped (rejoin): show it again */
            int w = 0;
            for (int i = 0; i < 4; i++)
                if (G.mywatch[i].until < G.mywatch[w].until)
                    w = i;
            G.mywatch[w].regions = m.regions;
            G.mywatch[w].until = (int32_t)m.until;
            break;
        }
        int slot = 0;
        for (int i = 0; i < 16; i++)
            if (G.notice[i].until < G.notice[slot].until)
                slot = i;
        G.notice[slot].regions = m.regions;
        G.notice[slot].from = (int32_t)m.tick;
        G.notice[slot].until = (int32_t)m.until;
        break;
    }
    case MSG_WATCH_RESULT:
        if (m.a >= G.n || m.b >= G.map.n || m.dest >= G.map.n)
            return;
        region_name(m.b, rn);
        region_name(m.dest, rd);
        snprintf(line, sizeof line, "[斥候] %s 的 %d 人從 %s 出發，目的地 %s", pn(m.a), m.count, rn, rd);
        log_line(TONE_ALERT, line);
        G.stat_intel++;
        break;
    case MSG_TAP_BEGIN:
        if (m.a >= G.n || m.b >= G.n)
            return;
        if (m.role == 1) {
            int slot = 0;
            for (int i = 0; i < 4; i++)
                if (G.mytap[i].until < G.mytap[slot].until)
                    slot = i;
            G.mytap[slot].a = (int8_t)m.a;
            G.mytap[slot].b = (int8_t)m.b;
            G.mytap[slot].until = (int32_t)m.until;
            snprintf(line, sizeof line, "細作開始盯 %s 和 %s 的密函", pn(m.a), pn(m.b));
            log_line(TONE_LINE, line);
        } else if (m.a == G.me || m.b == G.me) { /* quietly copy our lines; nothing on screen (5.5) */
            G.copy_until[m.a == G.me ? m.b : m.a] = (int32_t)m.until;
        }
        break;
    case MSG_NOISE:
        if (m.a < G.n) {
            snprintf(line, sizeof line, "與 %s 往來的密函似乎被人截看……", pn(m.a));
            log_line(TONE_ALERT, line);
        }
        break;
    }
}
