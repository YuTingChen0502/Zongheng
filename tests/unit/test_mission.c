/* test_mission.c - secret missions (R1.6): dealing and checking */
#include <string.h>

#include "check.h"
#include "mission.h"

int main(void)
{
    static Map m;
    static World w;
    Params p;
    char err[128];
    CHECK(map_load_grid(&m, "maps/short6.txt", 6, err, sizeof err) == 0);
    params_short(&p, 6);
    engine_init(&w, &m, &p, 1);

    /* dealing: every mission is well formed, AHEAD never names ourselves, every kind shows up */
    Rng rng;
    rng_seed(&rng, 99);
    int seen[MISSION_KINDS] = {0};
    for (int round = 0; round < 200; round++) {
        Mission ms[MAX_P];
        mission_deal(&rng, &m, 6, ms);
        for (int k = 0; k < 6; k++) {
            CHECK(mission_valid(&m, 6, k, &ms[k]));
            CHECK(ms[k].kind != MISSION_AHEAD || ms[k].arg != k);
            seen[ms[k].kind]++;
        }
        CHECK(ms[6].kind == MISSION_NONE && ms[7].kind == MISSION_NONE);
    }
    for (int k = 1; k < MISSION_KINDS; k++)
        CHECK(seen[k] > 0);

    /* garbage from the wire is never valid */
    Mission bad = {MISSION_HOLD, (uint8_t)m.hq[0]}; /* an HQ, not a neutral territory */
    CHECK(!mission_valid(&m, 6, 0, &bad));
    bad = (Mission){MISSION_AHEAD, 6};
    CHECK(!mission_valid(&m, 6, 0, &bad));
    bad = (Mission){9, 0};
    CHECK(!mission_valid(&m, 6, 0, &bad));
    CHECK(!mission_done(&w, &m, 6, 0, &bad));

    /* HOLD */
    int t = -1;
    for (int r = 0; r < m.n && t < 0; r++)
        if (m.type[r] == REGION_NEUTRAL)
            t = r;
    Mission hold = {MISSION_HOLD, (uint8_t)t};
    CHECK(!mission_done(&w, &m, 6, 2, &hold));
    w.region[t].owner = 2;
    CHECK(mission_done(&w, &m, 6, 2, &hold));
    CHECK(!mission_done(&w, &m, 6, 3, &hold));

    /* AHEAD: strictly more points */
    Mission ahead = {MISSION_AHEAD, 1};
    w.score[0] = w.score[1] = 500;
    CHECK(!mission_done(&w, &m, 6, 0, &ahead));
    w.score[0] = 501;
    CHECK(mission_done(&w, &m, 6, 0, &ahead));

    /* WIDE: its HQ plus territory t from the HOLD check */
    Mission wide = {MISSION_WIDE, 2};
    CHECK(mission_owned(&w, &m, 2) == 2);
    CHECK(mission_done(&w, &m, 6, 2, &wide));
    wide.arg = 3;
    CHECK(!mission_done(&w, &m, 6, 2, &wide));

    /* ALLY: alone in an "alliance" does not count; a member or a leader with a member does */
    Mission ally = {MISSION_ALLY, 0};
    CHECK(!mission_done(&w, &m, 6, 4, &ally));
    w.alliance[0].used = true;
    w.alliance[0].leader = 4;
    w.alliance[0].nmembers = 0;
    CHECK(!mission_done(&w, &m, 6, 4, &ally));
    w.alliance[0].members[0] = 5;
    w.alliance[0].nmembers = 1;
    CHECK(mission_done(&w, &m, 6, 4, &ally));
    CHECK(mission_done(&w, &m, 6, 5, &ally));
    CHECK(!mission_done(&w, &m, 6, 3, &ally));

    char text[64];
    mission_text(&m, &hold, text, sizeof text);
    CHECK(strstr(text, "佔有") != NULL);
    CHECK_DONE("test_mission");
}
