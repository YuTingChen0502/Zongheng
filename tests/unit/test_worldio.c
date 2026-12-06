/* test_worldio.c - World <-> bytes for the 5.8 resync */
#include <string.h>

#include "bot_brain.h"
#include "check.h"
#include "engine.h"
#include "worldio.h"

static TickInput in;
static int me_now;
static void io_cmd(void *ctx, const Cmd *c)
{
    (void)ctx;
    if (in.ncmd[me_now] < MAX_CMDS)
        in.cmd[me_now][in.ncmd[me_now]++] = *c;
}
static bool io_move(void *ctx, int from, int count, int dest)
{
    (void)ctx;
    (void)dest;
    Cmd c;
    memset(&c, 0, sizeof c);
    c.op = CMD_DEPART; /* destination never revealed: the march returns (R3.5), fine for this test */
    c.u.depart.from = (uint8_t)from;
    c.u.depart.count = (uint16_t)count;
    io_cmd(NULL, &c);
    return true;
}

int main(void)
{
    static Map m;
    static World w, back, again;
    Params p;
    char err[128];
    CHECK(map_load_grid(&m, "maps/grid7.txt", 4, err, sizeof err) == 0);
    params_short(&p, 4);
    engine_init(&w, &m, &p, 42);
    Rng rng;
    rng_seed(&rng, 7);
    Events ev;
    for (int t = 0; t < 200; t++) { /* a world with marches, owners, alliances and scores in it */
        memset(&in, 0, sizeof in);
        for (int k = 0; k < 4; k++) {
            me_now = k;
            BotView v = {&w, &m, &p, 4, k, NULL, 0, &rng};
            BotIO io = {NULL, io_cmd, io_move, NULL, NULL};
            bot_decide(&v, &io);
        }
        engine_step(&w, &m, &p, &in, &ev);
    }
    static uint8_t buf[WORLD_PACKED_MAX], buf2[WORLD_PACKED_MAX];
    int n = world_pack(&w, buf, sizeof buf);
    CHECK(n > 0);
    CHECK(world_unpack(buf, (size_t)n, &back) == 0);
    CHECK(world_fingerprint(&back) == world_fingerprint(&w));
    CHECK(world_pack(&back, buf2, sizeof buf2) == n && memcmp(buf, buf2, (size_t)n) == 0);
    /* the copy keeps running exactly like the original */
    again = w;
    for (int t = 0; t < 50; t++) {
        memset(&in, 0, sizeof in);
        engine_step(&again, &m, &p, &in, &ev);
        engine_step(&back, &m, &p, &in, &ev);
    }
    CHECK(world_fingerprint(&back) == world_fingerprint(&again));
    CHECK(world_unpack(buf, (size_t)n - 1, &back) == -1); /* truncated */
    CHECK(world_pack(&w, buf, 100) == -1);               /* too small */
    CHECK_DONE("test_worldio");
}
