/* spectate.c - secret missions (R1.6) and spectators (5.12), both P1
 *
 * Missions: dealt with the server's own dice when the match is set up, told to each player
 * alone at the start (and again when it rejoins), revealed to everyone at the end and
 * written to the .zhlog so zh-replay can show them.
 *
 * Spectators: a connection that sends MSG_SPECTATE instead of MSG_JOIN. It gets the setup
 * (no addresses: it never meets the players), the command log so far, every new record as
 * it is logged, and the missions and MSG_END at the end. It sends only heartbeats, so nobody
 * ever waits for it.
 */
#include "server.h"

#include "mission.h"

void deal_missions(void)
{
    mission_deal(&S.card_rng, &S.map, S.nplayers, S.mission);
}

void send_mission(int p)
{
    uint8_t b[2] = {S.mission[p].kind, S.mission[p].arg};
    if (S.by_player[p] >= 0)
        send_to(S.by_player[p], MSG_MISSION, b, sizeof b);
}

void to_spectators(uint8_t type, const void *p, uint16_t len)
{
    for (int i = 0; i < MAX_CONN; i++)
        if (S.conn[i].fd >= 0 && S.conn[i].spectator)
            send_to(i, type, p, len);
}

/* The setup without anyone's address, then everything logged so far. */
static void spectator_catch_up(int i)
{
    static SetupMsg m;
    static uint8_t buf[FRAME_MAX_PAYLOAD];
    m = S.setup;
    m.you = 0;
    memset(m.ip, 0, sizeof m.ip);
    memset(m.port, 0, sizeof m.port);
    int len = proto_encode_setup(buf, sizeof buf, &m);
    if (len > 0)
        send_to(i, MSG_GAME_SETUP, buf, (uint16_t)len);
    for (size_t off = 0; off < S.hist_len && S.conn[i].fd >= 0;) {
        size_t end = proto_log_chunk(S.hist, S.hist_len, off, FRAME_MAX_PAYLOAD);
        if (end == off)
            break;
        send_to(i, MSG_CMD_LOG, S.hist + off, (uint16_t)(end - off));
        off = end;
    }
}

/* The setup changed (the match was set up, or seats were refilled after a mesh timeout). */
void spectators_setup(void)
{
    for (int i = 0; i < MAX_CONN; i++)
        if (S.conn[i].fd >= 0 && S.conn[i].spectator)
            spectator_catch_up(i);
}

void on_spectate(int i, const uint8_t *p, uint16_t len)
{
    Conn *c = &S.conn[i];
    if (c->joined || c->spectator || len != 2) {
        anomaly(c, MSG_SPECTATE);
        return;
    }
    unsigned v = (unsigned)(p[0] << 8 | p[1]);
    if (v != PROTO_VERSION) {
        char why[96];
        snprintf(why, sizeof why, "協定版本不同（你 %u，server %u）：請用同一版程式", v, PROTO_VERSION);
        refuse(i, why);
        return;
    }
    if (S.state == S_ENDED) {
        refuse(i, "這一局已經結束了");
        return;
    }
    c->spectator = true;
    snprintf(c->name, sizeof c->name, "spectator");
    printf("[server] a spectator connected (state %s, %zu bytes of log so far)\n", state_name[S.state], S.hist_len);
    if (S.state != S_WAIT_PLAYERS)
        spectator_catch_up(i);
}

/* The end: everyone's mission, whether the log says it was done, and the reveal to all. */
void end_missions(void)
{
    static World w;
    bool have = replay_log(S.params.match_ticks, &w);
    uint8_t b[1 + 2 * MAX_P];
    b[0] = (uint8_t)S.nplayers;
    for (int p = 0; p < S.nplayers; p++) {
        const Mission *m = &S.mission[p];
        b[1 + 2 * p] = m->kind;
        b[2 + 2 * p] = m->arg;
        log_push(0, LOG_MISSION | p, b + 1 + 2 * p, 2);
        char text[64];
        mission_text(&S.map, m, text, sizeof text);
        printf("[server] mission %c: %s -> %s\n", 'A' + p, text,
               !have ? "unknown (log incomplete)" : mission_done(&w, &S.map, S.nplayers, p, m) ? "DONE" : "not done");
    }
    uint16_t len = (uint16_t)(1 + 2 * S.nplayers);
    broadcast(MSG_MISSIONS, b, len);
    to_spectators(MSG_MISSIONS, b, len);
}
