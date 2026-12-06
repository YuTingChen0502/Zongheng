/* drop.c - disconnect handling: query, merge, common offline tick (design doc 5.7) */
#include "server.h"

bool ring_put(CmdRing *r, uint32_t tick, const Cmd *cmds, uint8_t n)
{
    int s = (int)(tick % RING);
    if (r->have[s] && r->tick[s] == tick)
        return false; /* already held; X sent it, so the content is the same (5.7 step 3) */
    r->have[s] = true;
    r->tick[s] = tick;
    r->ncmd[s] = n;
    memcpy(r->cmd[s], cmds, n * sizeof *cmds);
    return true;
}

/* ---------- backup relay (5.7, P1) ----------
 * Only one link is down: a waits for x, but x still talks to us. The server has every tick of x's
 * commands (the copies), so it forwards them to a until the match ends. This is the only time
 * tick commands go through the server, and only for that pair. */

static void relay_one(int a, int x, uint32_t tick, const Cmd *cmds, uint8_t n)
{
    uint8_t buf[1100];
    buf[0] = (uint8_t)x;
    int len = proto_encode_tick(buf + 1, sizeof buf - 1, tick, cmds, n);
    if (len > 0 && S.by_player[a] >= 0)
        send_to(S.by_player[a], MSG_RELAY, buf, (uint16_t)(len + 1));
}

void relay_start(int a, int x, uint32_t from_tick)
{
    bool fresh = !((S.relay[a] >> x) & 1);
    S.relay[a] |= 1u << x;
    int sent = 0;
    for (int s = 0; s < RING; s++) /* what a is missing already: everything we hold from its stuck tick on */
        if (S.copies[x].have[s] && S.copies[x].tick[s] >= from_tick) {
            relay_one(a, x, S.copies[x].tick[s], S.copies[x].cmd[s], S.copies[x].ncmd[s]);
            sent++;
        }
    if (fresh)
        printf("[server] backup relay: player %d lost its link to player %d, who is still here; relaying "
               "player %d's commands to player %d (%d tick(s) at once)\n", a, x, x, a, sent);
}

/* A new command copy from x: on to everyone who relies on the relay for x. */
void relay_copy(int x, const uint8_t *payload, uint16_t len)
{
    for (int a = 0; a < S.nplayers; a++)
        if ((S.relay[a] >> x) & 1 && S.by_player[a] >= 0 && S.conn[S.by_player[a]].fd >= 0 && counted(a)) {
            uint8_t buf[1100];
            if (len + 1u > sizeof buf)
                return;
            buf[0] = (uint8_t)x;
            memcpy(buf + 1, payload, len);
            send_to(S.by_player[a], MSG_RELAY, buf, (uint16_t)(len + 1));
        }
}

/* ---------- disconnect handling (5.7) ---------- */

static void start_next_drop(void);
static bool sending_queries; /* a failed send inside the query loop must not finish the drop early */

void finish_drop(void)
{
    int x = S.dropping;
    /* L = the last tick of X's commands anybody holds. The first cmd_delay ticks carry no
     * commands by definition (5.6 step 5), so a player lost before sending anything is
     * offline from tick cmd_delay. */
    int64_t last = S.params.cmd_delay - 1;
    if (S.rejoin_from[x] && last < (int64_t)S.rejoin_from[x] - 1)
        last = (int64_t)S.rejoin_from[x] - 1; /* back from that tick: never offline before it */
    for (int s = 0; s < RING; s++)
        if (S.merged.have[s] && (int64_t)S.merged.tick[s] > last)
            last = S.merged.tick[s];

    static CmdBatch b;
    static uint8_t buf[FRAME_MAX_PAYLOAD];
    memset(&b, 0, sizeof b);
    b.peer = (uint8_t)x;
    b.from_tick = (uint32_t)(last + 1);
    int relayed = 0; /* commands that reached somebody but not our log: the partial delivery */
    for (int64_t t = last - RING + 1; t <= last; t++) { /* in tick order */
        if (t < 0)
            continue;
        int s = (int)(t % RING);
        if (!S.merged.have[s] || S.merged.tick[s] != (uint32_t)t)
            continue;
        b.rec[b.n].tick = (uint32_t)t;
        b.rec[b.n].ncmd = S.merged.ncmd[s];
        memcpy(b.rec[b.n].cmd, S.merged.cmd[s], S.merged.ncmd[s] * sizeof(Cmd));
        if (t > S.copy_hi[x]) { /* keep the command log complete for replay */
            uint8_t one[1024];
            int len = proto_encode_tick(one, sizeof one, (uint32_t)t, S.merged.cmd[s], S.merged.ncmd[s]);
            if (len >= 0)
                record((uint32_t)t, x, one, (uint16_t)len);
            relayed++;
        }
        b.n++;
    }
    int len = proto_encode_offline(buf, sizeof buf, &b);
    if (len < 0) {
        fprintf(stderr, "[server] cannot encode offline announcement for player %d\n", x);
        len = 0;
    }
    S.pstate[x] = P_OFFLINE;
    S.conn[S.by_player[x]].offline = true;
    S.fwd_below[x] = 0;
    record(b.from_tick, LOG_OFFLINE | x, NULL, 0); /* log marker: player x offline from this tick */
    printf("[server] player %d (%s) offline from tick %u: our copies reached tick %lld, %d command tick(s) "
           "relayed from other players, %u sent in the announcement\n",
           x, S.conn[S.by_player[x]].name, b.from_tick, (long long)S.copy_hi[x], relayed, (unsigned)b.n);
    if (len > 0)
        broadcast(MSG_OFFLINE, buf, (uint16_t)len);
    S.dropping = -1;
    S.awaiting = 0;
    start_next_drop();
    if (S.state == S_RUNNING)
        maybe_end(); /* the rest may already have finished */
}

/* 5.7 step 2: ask everyone still here which of X's commands they hold. */
static void start_next_drop(void)
{
    if (S.dropping >= 0 || !S.drop_queue || S.state != S_RUNNING)
        return;
    int x = __builtin_ctz(S.drop_queue);
    S.drop_queue &= ~(1u << x);
    S.dropping = x;
    S.merged = S.copies[x];
    S.awaiting = 0;
    uint8_t q = (uint8_t)x;
    for (int p = 0; p < S.nplayers; p++) {
        int i = S.by_player[p];
        if (p != x && counted(p) && S.conn[i].fd >= 0 && !S.conn[i].reported)
            S.awaiting |= 1u << p; /* a player who already finished the match has nothing left to compute */
    }
    sending_queries = true;
    for (int p = 0; p < S.nplayers; p++)
        if (S.awaiting & (1u << p))
            send_to(S.by_player[p], MSG_CMD_QUERY, &q, 1); /* a failed send drops p from awaiting */
    sending_queries = false;
    printf("[server] player %d (%s): command query sent to %d player(s)\n", x, S.conn[S.by_player[x]].name,
           __builtin_popcount(S.awaiting));
    if (!S.awaiting)
        finish_drop();
}

void request_drop(int p, const char *why)
{
    if (S.state == S_RUNNING && S.pstate[p] == P_REJOINING) {
        /* nobody counts on it yet: no query, no announcement */
        printf("[server] player %d (%s) lost while rejoining (%s), back to OFFLINE\n", p,
               S.conn[S.by_player[p]].name, why);
        S.pstate[p] = P_OFFLINE;
        S.fwd_below[p] = 0;
        return;
    }
    if (S.state != S_RUNNING || S.pstate[p] == P_DROPPING || S.pstate[p] == P_OFFLINE)
        return;
    printf("[server] player %d (%s) %s -> DROPPING (%s)\n", p, S.conn[S.by_player[p]].name,
           pstate_name[S.pstate[p]], why);
    S.pstate[p] = P_DROPPING;
    S.drop_queue |= 1u << p;
    if (S.awaiting & (1u << p)) { /* lost while answering someone else's query: stop waiting for it */
        S.awaiting &= ~(1u << p);
        if (!S.awaiting && S.dropping >= 0 && !sending_queries) {
            finish_drop();
            return;
        }
    }
    start_next_drop();
}

void on_inventory(Conn *c, const uint8_t *p, uint16_t len)
{
    static CmdBatch b;
    if (proto_decode_inventory(p, len, &b) < 0) {
        fprintf(stderr, "[server] malformed command inventory from player %d\n", c->player);
        return;
    }
    if (b.peer != S.dropping || !(S.awaiting & (1u << c->player))) {
        anomaly(c, MSG_CMD_INVENTORY); /* late or unasked: the announcement already went out */
        return;
    }
    for (int i = 0; i < b.n; i++)
        ring_put(&S.merged, b.rec[i].tick, b.rec[i].cmd, b.rec[i].ncmd);
    S.awaiting &= ~(1u << c->player);
    if (!S.awaiting)
        finish_drop();
}
