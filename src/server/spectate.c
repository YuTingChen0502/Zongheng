/* spectate.c - spectators (5.12), P1 */
#include "server.h"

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
