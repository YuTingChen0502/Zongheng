/* rejoin.c - rejoin (P1): catch up from the command log and re-mesh (5.7) */
#include "client.h"

/* Rejoin (P1): the welcome (from_tick 0, only to us, before the setup) or the announcement
 * that player x is back from from_tick (x may be us). Caller holds G.mx. */
void on_rejoin(const uint8_t *p, uint16_t len)
{
    RejoinMsg m;
    if (proto_decode_rejoin(p, len, &m) < 0) {
        anomaly("server", MSG_REJOIN);
        return;
    }
    if (m.from_tick == 0) {
        if (G.state != C_WAIT_SETUP) {
            anomaly("server", MSG_REJOIN);
            return;
        }
        G.rejoining = true;
        G.rejoin_at = INT32_MAX;
        G.catchup_to = m.now_tick > (uint32_t)INT32_MAX ? INT32_MAX : (int32_t)m.now_tick;
        say("rejoining a running match: catching up to tick %d from the server's log", G.catchup_to);
        return;
    }
    if (G.state != C_RUNNING || m.peer >= G.n || m.from_tick > (uint32_t)INT32_MAX) {
        anomaly("server", MSG_REJOIN);
        return;
    }
    int x = m.peer;
    int32_t back = (int32_t)m.from_tick;
    if (back < G.cur_tick)
        say("BUG: player %d is back from tick %d but we already computed tick %d", x, back, G.cur_tick - 1);
    G.setup.ip[x] = m.ip;
    G.setup.port[x] = m.port;
    G.online_from[x] = back;
    if (x == G.me) {
        G.rejoin_at = back;
        say("back in the match from tick %d", back);
        for (int j = G.me + 1; j < G.n; j++) /* the lower id dials; skip seats nobody will answer */
            if (G.peer_fd[j] < 0 && (!G.world.offline[j] || G.online_from[j] != INT32_MAX))
                dial_peer(j);
    } else {
        G.frozen[x] = false;
        say("%s 回到對局，從第 %d 拍起重新參與", G.setup.name[x], back);
        if (G.peer_fd[x] >= 0)
            resend_own(x);
        else if (G.me < x && G.rejoin_at != INT32_MAX) /* still catching up: we dial on our own return */
            dial_peer(x);
    }
    pthread_cond_broadcast(&G.cv);
}

/* MSG_CMD_LOG: records of the server's command log while we catch up. Caller holds G.mx. */
void on_cmd_log(const uint8_t *p, uint16_t len)
{
    if (G.state != C_RUNNING || !G.hist) {
        anomaly("server", MSG_CMD_LOG);
        return;
    }
    for (size_t off = 0; off < len;) {
        uint32_t tick;
        uint8_t player;
        const uint8_t *payload;
        uint16_t plen;
        int used = proto_decode_log_rec(p + off, len - off, &tick, &player, &payload, &plen);
        if (used < 0) {
            say("malformed command log from the server");
            break;
        }
        if (cmdlog_add_record(G.hist, tick, player, payload, plen) < 0) {
            say("out of memory for the command log");
            G.quit = true;
            break;
        }
        /* Another player's return announced before we connected reaches us only as this marker:
         * remember it as the announcement would have, so we dial it on our own return. */
        int k = player & 0x3f;
        if (plen == 0 && k < G.n && k != G.me && tick <= (uint32_t)INT32_MAX) {
            if ((player & (LOG_ONLINE | LOG_OFFLINE)) == LOG_ONLINE)
                G.online_from[k] = (int32_t)tick;
            else if ((player & (LOG_ONLINE | LOG_OFFLINE)) == LOG_OFFLINE && G.online_from[k] != INT32_MAX &&
                     (int32_t)tick <= G.online_from[k])
                G.online_from[k] = INT32_MAX; /* lost again before it was back */
        }
        off += (size_t)used;
    }
    pthread_cond_broadcast(&G.cv);
}
