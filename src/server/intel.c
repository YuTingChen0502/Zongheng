/* intel.c - intel cards: deal, check and relay watch and tap (R6.6, 5.5) */
#include "server.h"

/* ---------- intel cards (R6.6, 5.5) ----------
 * The server cannot step the game, so it trusts a client's file claim (deduplicated, capped
 * at the hand limit) but checks every card use against the kinds it dealt, and every
 * destination delivery against the commitment in that player's own command copy. */

uint32_t server_tick(void) /* roughly the tick the match is at: the newest copy minus the delay */
{
    int64_t hi = 0;
    for (int k = 0; k < S.nplayers; k++)
        if (S.copy_hi[k] > hi)
            hi = S.copy_hi[k];
    return hi > S.params.cmd_delay ? (uint32_t)(hi - S.params.cmd_delay) : 0;
}

static void send_player(int k, uint8_t type, const void *p, uint16_t len)
{
    if (k >= 0 && k < S.nplayers && S.by_player[k] >= 0)
        send_to(S.by_player[k], type, p, len);
}

void send_intel(int k, uint8_t type, const IntelMsg *m)
{
    uint8_t buf[64];
    int len = proto_encode_intel(buf, sizeof buf, type, m);
    if (len > 0)
        send_player(k, type, buf, (uint16_t)len);
}

void remember_departs(int k, uint32_t tick, const Cmd *cmds, uint8_t n)
{
    for (int i = 0; i < n; i++) {
        if (cmds[i].op != CMD_DEPART)
            continue;
        uint16_t id = cmds[i].u.depart.depart_id;
        DepartCopy *d = &S.departs[k][id % 256];
        d->used = true;
        d->id = id;
        d->from = cmds[i].u.depart.from;
        d->count = cmds[i].u.depart.count;
        d->tick = tick;
        memcpy(d->commit, cmds[i].u.depart.commit, COMMIT_LEN);
    }
}

static void use_card(int k, const IntelMsg *m)
{
    int at = -1;
    for (int i = 0; i < S.nhand[k] && at < 0; i++)
        if (S.hand[k][i] == m->kind)
            at = i;
    if (at < 0) {
        printf("[server] player %d used a card it does not hold, ignored\n", k);
        return;
    }
    if (m->kind == CARD_WATCH ? m->a >= S.map.n : (m->a >= S.nplayers || m->b >= S.nplayers || m->a == m->b)) {
        printf("[server] player %d used a card on a bad target, ignored\n", k);
        return;
    }
    S.hand[k][at] = S.hand[k][--S.nhand[k]];
    IntelMsg out;
    memset(&out, 0, sizeof out);
    if (m->kind == CARD_WATCH) {
        uint64_t regions = 1ULL << m->a;
        for (int i = 0; i < S.map.nadj[m->a]; i++)
            regions |= 1ULL << S.map.adj[m->a][i];
        int slot = -1;
        for (int i = 0; i < 16 && slot < 0; i++)
            if (!S.watch[i].used || S.watch[i].until < server_tick())
                slot = i;
        if (slot < 0)
            return;
        S.watch[slot].used = true;
        S.watch[slot].watcher = (uint8_t)k;
        S.watch[slot].regions = regions;
        S.watch[slot].from = m->tick;
        S.watch[slot].until = m->tick + (uint32_t)S.params.watch_ticks;
        out.tick = S.watch[slot].from;
        out.until = S.watch[slot].until;
        out.regions = regions;
        for (int q = 0; q < S.nplayers; q++) /* the notice never names the watcher (5.5 step 3) */
            if (q != k)
                send_intel(q, MSG_WATCH_NOTICE, &out);
        printf("[server] player %d watches region %d until tick %u\n", k, m->a, out.until);
    } else {
        int slot = -1;
        for (int i = 0; i < 16 && slot < 0; i++)
            if (!S.tap[i].used || S.tap[i].until < server_tick())
                slot = i;
        if (slot < 0)
            return;
        S.tap[slot].used = true;
        S.tap[slot].listener = (uint8_t)k;
        S.tap[slot].a = m->a;
        S.tap[slot].b = m->b;
        S.tap[slot].until = m->tick + (uint32_t)S.params.tap_ticks;
        out.a = m->a;
        out.b = m->b;
        out.until = S.tap[slot].until;
        out.role = 1;
        send_intel(k, MSG_TAP_BEGIN, &out);
        out.role = 0;
        send_intel(m->a, MSG_TAP_BEGIN, &out);
        send_intel(m->b, MSG_TAP_BEGIN, &out);
        for (int e = 0; e < 2; e++) { /* R6.6: each tapped player may hear noise, rolled separately */
            int who = e ? m->b : m->a;
            if ((int)rng_below(&S.card_rng, 100) < S.params.noise_pct) {
                IntelMsg nz;
                memset(&nz, 0, sizeof nz);
                nz.a = e ? m->a : m->b;
                send_intel(who, MSG_NOISE, &nz);
            }
        }
        printf("[server] player %d taps %d<->%d until tick %u\n", k, m->a, m->b, out.until);
    }
}

void on_intel(int k, uint8_t type, const uint8_t *p, uint16_t len)
{
    IntelMsg m;
    if (type == MSG_LINE_COPY) {
        uint8_t to;
        char text[LINE_TEXT_MAX + 1];
        uint8_t buf[LINE_TEXT_MAX + 8];
        if (len < 1 || proto_decode_line(p + 1, len - 1u, text, sizeof text) < 0) /* to u8 | line text */
            return;
        to = p[0];
        int n = proto_encode_tap_text(buf, sizeof buf, (uint8_t)k, to, text);
        for (int i = 0; i < 16 && n > 0; i++)
            if (S.tap[i].used && S.tap[i].until >= server_tick() &&
                ((S.tap[i].a == k && S.tap[i].b == to) || (S.tap[i].b == k && S.tap[i].a == to)))
                send_player(S.tap[i].listener, MSG_TAP_CONTENT, buf, (uint16_t)n);
        return;
    }
    if (proto_decode_intel(p, len, type, &m) < 0) {
        fprintf(stderr, "[server] malformed intel message 0x%02x from player %d\n", type, k);
        return;
    }
    if (type == MSG_FILE_TAKEN) {
        for (int i = 0; i < S.nclaimed[k]; i++)
            if (S.claimed[k][i].tick == m.tick && S.claimed[k][i].region == m.a)
                return; /* already dealt */
        if (S.nhand[k] >= S.params.hand_max || S.nhand[k] >= 8)
            return;
        int slot = S.nclaimed[k] < 8 ? S.nclaimed[k]++ : (int)(m.tick % 8);
        S.claimed[k][slot].tick = m.tick;
        S.claimed[k][slot].region = m.a;
        IntelMsg out;
        memset(&out, 0, sizeof out);
        out.kind = rng_below(&S.card_rng, 2) ? CARD_TAP : CARD_WATCH; /* 5.4: rolled here, told privately */
        S.hand[k][S.nhand[k]++] = out.kind;
        send_intel(k, MSG_CARD_KIND, &out);
        return;
    }
    if (type == MSG_CARD_USE) {
        use_card(k, &m);
        return;
    }
    /* MSG_DEST_DELIVER: check it against the commitment, then pass it to every watch it falls in */
    DepartCopy *d = &S.departs[k][m.id % 256];
    uint8_t commit[COMMIT_LEN];
    engine_commit(m.dest, m.nonce, m.id, commit);
    if (!d->used || d->id != m.id || memcmp(commit, d->commit, COMMIT_LEN) != 0) {
        printf("[server] player %d delivered a destination that does not match its commitment, ignored\n", k);
        return;
    }
    IntelMsg out;
    memset(&out, 0, sizeof out);
    out.a = (uint8_t)k;
    out.b = d->from;
    out.count = d->count;
    out.id = d->id;
    out.dest = m.dest;
    for (int i = 0; i < 16; i++)
        if (S.watch[i].used && S.watch[i].watcher != k && (S.watch[i].regions >> d->from & 1) &&
            d->tick >= S.watch[i].from && d->tick < S.watch[i].until)
            send_intel(S.watch[i].watcher, MSG_WATCH_RESULT, &out);
}
