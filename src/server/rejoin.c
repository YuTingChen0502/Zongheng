/* rejoin.c - rejoin a running match after a disconnect (P1, 5.7) */
#include "server.h"

/* ---------- rejoin (P1) ----------
 * A JOIN mid-match with the name of an offline player takes that seat back: the player gets
 * the setup, its cards and the whole command log (in chunks of whole records), then every
 * new record while it catches up. When it says it is caught up we pick the tick it returns
 * on, a little ahead so the announcement reaches everyone before they compute that tick. */

/* The reason as the player reads it (the server log keeps the English one the tests look for). */
static const char *why_zh(const char *why)
{
    if (strstr(why, "no player"))
        return "重連被拒：這一局沒有這個名稱的玩家";
    if (strstr(why, "not been declared"))
        return "重連被拒：這個名稱還在線上（或 server 還沒宣告他離線，請稍候再試）";
    if (strstr(why, "incomplete"))
        return "重連被拒：server 的指令紀錄不完整";
    return "重連被拒：離結束太近了";
}

void rejoin(int i, const JoinMsg *j)
{
    Conn *c = &S.conn[i];
    int k = -1;
    for (int p = 0; p < S.nplayers && k < 0; p++)
        if (strncmp(S.conn[S.by_player[p]].name, j->name, sizeof c->name) == 0)
            k = p;
    const char *why = NULL;
    if (k < 0)
        why = "no player of that name in this match";
    else if (S.pstate[k] != P_OFFLINE)
        why = "that player has not been declared offline";
    else if (S.hist_broken)
        why = "the command history is incomplete";
    else if (S.hist_hi + 1 + REJOIN_MARGIN + REJOIN_MIN_LEFT >= S.params.match_ticks)
        why = "too close to the end of the match";
    if (why) {
        printf("[server] rejoin refused for %s: %s\n", j->name, why);
        refuse(i, why_zh(why));
        return;
    }

    S.conn[S.by_player[k]].player = -1; /* the old slot's socket is long closed; free it */
    c->joined = true;
    c->player = k;
    memcpy(c->name, j->name, sizeof c->name);
    c->port = j->listen_port;
    c->ip = net_peer_ipv4(c->fd);
    c->mesh_done = true;
    S.by_player[k] = i;
    S.setup.ip[k] = c->ip;
    S.setup.port[k] = c->port;
    S.pstate[k] = P_REJOINING;
    memset(&S.copies[k], 0, sizeof S.copies[k]);
    S.fwd_below[k] = UINT32_MAX;

    static uint8_t buf[FRAME_MAX_PAYLOAD];
    RejoinMsg w = {(uint8_t)k, 0, c->ip, c->port, server_tick()};
    int len = proto_encode_rejoin(buf, sizeof buf, &w);
    send_to(i, MSG_REJOIN, buf, (uint16_t)len);
    send_setup(k);
    send_mission(k); /* its secret mission: only it and we know it (R1.6) */
    for (int h = 0; h < S.nhand[k]; h++) { /* the kinds it held are private: only we know them (5.4) */
        IntelMsg m;
        memset(&m, 0, sizeof m);
        m.kind = S.hand[k][h];
        send_intel(k, MSG_CARD_KIND, &m);
    }
    /* Watches and taps still running: the notices went out while it was gone (PR #11 left this gap).
     * Its own watch and tap come back too, so its screen shows them again. */
    uint32_t now = server_tick();
    for (int s = 0; s < 16; s++) {
        IntelMsg m;
        memset(&m, 0, sizeof m);
        if (S.watch[s].used && S.watch[s].until > now) {
            m.tick = S.watch[s].from;
            m.until = S.watch[s].until;
            m.regions = S.watch[s].regions;
            m.role = S.watch[s].watcher == k;
            send_intel(k, MSG_WATCH_NOTICE, &m);
        }
        if (S.tap[s].used && S.tap[s].until > now &&
            (S.tap[s].listener == k || S.tap[s].a == k || S.tap[s].b == k)) {
            m.a = S.tap[s].a;
            m.b = S.tap[s].b;
            m.until = S.tap[s].until;
            m.role = S.tap[s].listener == k;
            send_intel(k, MSG_TAP_BEGIN, &m);
        }
    }
    int chunks = 0;
    for (size_t off = 0; off < S.hist_len && c->fd >= 0; chunks++) {
        size_t end = proto_log_chunk(S.hist, S.hist_len, off, FRAME_MAX_PAYLOAD);
        if (end == off)
            break;
        send_to(i, MSG_CMD_LOG, S.hist + off, (uint16_t)(end - off));
        off = end;
    }
    printf("[server] player %d (%s) is rejoining: %zu bytes of command log in %d chunk(s), catch up to tick %u\n",
           k, c->name, S.hist_len, chunks, w.now_tick);
}

void rejoin_ready(int i)
{
    Conn *c = &S.conn[i];
    int k = c->player;
    uint32_t back = (uint32_t)(S.hist_hi + 1 + REJOIN_MARGIN);
    if (back >= (uint32_t)S.params.match_ticks) {
        printf("[server] rejoin refused for %s: the match ends before it could return\n", c->name);
        refuse(i, "重連被拒：還沒回到場上比賽就結束了");
        return;
    }
    S.pstate[k] = P_ONLINE;
    S.fwd_below[k] = back;   /* ticks before `back` still come from the log */
    S.rejoin_from[k] = back; /* a later drop is never before this (finish_drop) */
    record(back, LOG_ONLINE | k, NULL, 0);
    uint8_t buf[32];
    for (int p = 0; p < S.nplayers; p++) { /* also to anyone else still catching up: it must know */
        RejoinMsg m = {(uint8_t)k, back, addr_for(p, c->ip), c->port, server_tick()};
        int len = proto_encode_rejoin(buf, sizeof buf, &m);
        if (S.by_player[p] >= 0 && S.conn[S.by_player[p]].fd >= 0)
            send_to(S.by_player[p], MSG_REJOIN, buf, (uint16_t)len);
    }
    printf("[server] player %d (%s) rejoins from tick %u\n", k, c->name, back);
}
