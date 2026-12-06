/* resync.c - after a desync, take a correct world and carry on (design doc 5.8, P1)
 *
 * Every 〔對帳間隔〕 we keep a copy of our world (the one we fingerprint). When the server finds a
 * mismatch it asks one player whose fingerprint is right for its copy, checks it, and sends it to
 * the players whose fingerprint was wrong. They replace their world at that tick and compute the
 * ticks since then again from the inputs they kept, so they are back in step without stopping. */
#include "client.h"

#include "worldio.h"

static uint32_t u32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* The tick thread just fingerprinted G.world (its tick is `tick`): keep it. Caller holds G.mx. */
void resync_keep(int32_t tick)
{
    int s = (int)((tick / (G.params.reconcile_ticks > 0 ? G.params.reconcile_ticks : 1)) % 4);
    G.snap[s].tick = tick;
    G.snap[s].w = G.world;
}

/* The server asks for our world at a fingerprint tick (we were on the right side). Caller holds G.mx. */
void on_world_req(const uint8_t *p, uint16_t len)
{
    static uint8_t buf[4 + WORLD_PACKED_MAX];
    if (G.state != C_RUNNING || len != 4) {
        anomaly("server", MSG_WORLD_REQ);
        return;
    }
    int32_t tick = (int32_t)u32(p);
    for (int s = 0; s < 4; s++) {
        if (G.snap[s].tick != tick || G.snap[s].w.tick != tick)
            continue;
        int n = world_pack(&G.snap[s].w, buf + 4, sizeof buf - 4);
        if (n < 0)
            return;
        memcpy(buf, p, 4);
        send_server(MSG_WORLD_DUMP, buf, (uint16_t)(n + 4));
        return;
    }
    say("server asked for our world at tick %d, which we no longer keep", tick);
}

/* A correct world: hand it to the tick thread, which owns G.world. Caller holds G.mx. */
void on_resync(const uint8_t *p, uint16_t len)
{
    if (G.state != C_RUNNING || len < 4) {
        anomaly("server", MSG_RESYNC);
        return;
    }
    uint8_t *b = malloc(len);
    if (!b)
        return;
    memcpy(b, p, len);
    free(G.resync_buf);
    G.resync_buf = b;
    G.resync_len = len;
    pthread_cond_broadcast(&G.cv);
}

/* On the tick thread, between ticks: take the world and recompute up to where we are. Caller holds G.mx. */
void resync_apply(void)
{
    static World w;
    Events ev;
    if (!G.resync_buf)
        return;
    uint8_t *b = G.resync_buf;
    uint16_t len = G.resync_len;
    G.resync_buf = NULL;
    int32_t tick = (int32_t)u32(b);
    bool ok = world_unpack(b + 4, len - 4u, &w) == 0 && w.tick == tick && tick <= G.cur_tick &&
              G.cur_tick - tick < WINDOW;
    for (int32_t t = tick; ok && t < G.cur_tick; t++)
        ok = G.in_tick[t % WINDOW] == t;
    free(b);
    if (!ok) {
        say("resync: the world from the server is too old or broken; still out of step");
        return;
    }
    for (int32_t t = tick; t < G.cur_tick; t++) /* the inputs were right; only our world was not */
        engine_step(&w, &G.map, &G.params, &G.in_hist[t % WINDOW], &ev);
    G.world = w;
    G.desync = false;
    G.resyncs++;
    say("對帳不一致：已從 server 取得第 %d 拍的正確世界，重算到第 %d 拍", tick, G.cur_tick);
}
