#include <string.h>

#include "check.h"
#include "engine.h"

int main(void)
{
    Map m;
    char err[128];
    CHECK(map_load_grid(&m, "maps/grid7.txt", 6, err, sizeof err) == 0);
    CHECK(m.w == 7 && m.h == 7 && m.n == 49);
    CHECK(m.type[0] == REGION_HQ && m.hq_of[0] == 0);
    CHECK(m.type[3] == REGION_GENERAL);       /* digit 7 is inactive with 6 players */
    CHECK(m.hq[4] == 21 && m.hq[5] == 27);    /* players 5 and 6: middle left/right */
    CHECK(m.type[24] == REGION_NEUTRAL);      /* centre */
    CHECK(map_adjacent(&m, 0, 1) && map_adjacent(&m, 0, 7) && !map_adjacent(&m, 0, 8));
    CHECK(map_adjacent(&m, 6, 13) && !map_adjacent(&m, 6, 7)); /* no wrap-around */
    CHECK(map_load_grid(&m, "maps/grid7.txt", 8, err, sizeof err) == 0 && m.type[3] == REGION_HQ);
    CHECK(map_parse_grid(&m, "1 .\n. . .\n", 1, err, sizeof err) == -1);  /* ragged */
    CHECK(map_parse_grid(&m, "1 .\n. .\n", 2, err, sizeof err) == -1);    /* missing HQ */

    Params p;
    params_short(&p, 6);
    CHECK(map_load_grid(&m, "maps/grid7.txt", 6, err, sizeof err) == 0);

    /* Two worlds fed the same input must stay identical (lockstep's core assumption). */
    static World a, b;
    static TickInput in;
    Events ev;
    memset(&in, 0, sizeof in);
    engine_init(&a, &m, &p, 42);
    engine_init(&b, &m, &p, 42);
    CHECK(a.region[0].owner == 0 && a.region[0].units[0] == 3);
    for (int t = 0; t < SEC(10); t++) {
        engine_step(&a, &m, &p, &in, &ev);
        engine_step(&b, &m, &p, &in, &ev);
    }
    CHECK(memcmp(&a, &b, sizeof a) == 0);
    CHECK(world_fingerprint(&a) == world_fingerprint(&b));
    CHECK(a.tick == SEC(10));
    CHECK(a.score[0] == 10 * p.territory_centi); /* R2.4: own HQ, 10 seconds */

    /* Endgame doubles territory points (R1.3). */
    engine_init(&a, &m, &p, 42);
    a.tick = p.match_ticks - p.endgame_ticks;
    for (int t = 0; t < TICKS_PER_SEC; t++)
        engine_step(&a, &m, &p, &in, &ev);
    CHECK(a.score[0] == 2 * p.territory_centi);

    /* Fog: player 0 at the top-left corner sees itself and two neighbours only. */
    View v;
    engine_init(&a, &m, &p, 42);
    make_view(&a, &m, 0, &v);
    int seen = 0;
    for (int r = 0; r < m.n; r++)
        seen += v.visible[r];
    CHECK(seen == 3 && v.visible[0] && v.visible[1] && v.visible[7]);
    CHECK(v.spotlit[0] && v.spotlit[5]); /* everyone tied at 0 */

    /* Same seed, same random stream; fingerprint changes when state does. */
    uint64_t f0 = world_fingerprint(&a);
    a.region[24].units[2] = 1;
    CHECK(world_fingerprint(&a) != f0);
    Rng r1, r2;
    rng_seed(&r1, 7);
    rng_seed(&r2, 7);
    for (int i = 0; i < 100; i++)
        CHECK(rng_next(&r1) == rng_next(&r2));
    CHECK(rng_below(&r1, 10) < 10);

    CHECK_DONE("test_engine");
}
