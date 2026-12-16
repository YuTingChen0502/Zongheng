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

    /* Terrain castle graph maps for 2-8 players load cleanly: 3 castles per player + great cities */
    {
        static const int ncity[9] = {0, 0, 1, 1, 2, 1, 3, 1, 4};
        for (int n = 2; n <= 8; n++) {
            char path[32];
            snprintf(path, sizeof path, "maps/short%d.txt", n);
            CHECK(map_load_grid(&m, path, n, err, sizeof err) == 0 && m.graph && m.n == 3 * n + ncity[n]);
            int pass = 0, city = 0;
            for (int r = 0; r < m.n; r++) {
                pass += m.kind[r] == KIND_PASS;
                city += m.kind[r] == KIND_CITY;
            }
            CHECK(pass == n && city == ncity[n]);
        }
        CHECK(map_load_grid(&m, "maps/std8.txt", 8, err, sizeof err) == 0 && m.graph && m.n == 28);
        /* every pass is named as one on the board: its name ends in 關 (Austin 12/16) */
        {
            static const char *const all[] = {"maps/short2.txt", "maps/short3.txt", "maps/short4.txt", "maps/short5.txt",
                                              "maps/short6.txt", "maps/short7.txt", "maps/short8.txt", "maps/std6.txt",
                                              "maps/std7.txt", "maps/std8.txt", "maps/qixiong7.txt", "maps/sanguo7.txt",
                                              "maps/chunqiu8.txt", "maps/chuhan8.txt"};
            for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
                CHECK(map_load_grid(&m, all[i], 2, err, sizeof err) == 0);
                for (int r = 0; r < m.n; r++) {
                    size_t l = strlen(m.label[r]);
                    if (m.kind[r] == KIND_PASS)
                        CHECK(l >= 3 && strcmp(m.label[r] + l - 3, "關") == 0);
                }
            }
        }
        CHECK(map_load_grid(&m, "maps/classic/std6.txt", 6, err, sizeof err) == 0 && m.graph && m.n == 12);
        /* 戰國七雄: 7 capitals, scenery lines, title; with 4 players the other capitals stay neutral */
        CHECK(map_load_grid(&m, "maps/qixiong7.txt", 7, err, sizeof err) == 0 && m.n == 20 && m.ntlines == 11);
        CHECK(strcmp(m.title, "戰國七雄") == 0 && m.tline_kind[0] == TLINE_RIVER && m.tline_kind[8] == TLINE_RANGE);
        CHECK(m.tline_kind[9] == TLINE_SEA && m.nlabels == 11 && strcmp(m.label_text[0], "秦") == 0);
        CHECK(map_load_grid(&m, "maps/qixiong7.txt", 4, err, sizeof err) == 0 && m.type[4] == REGION_NEUTRAL);
        CHECK(map_load_grid(&m, "maps/qixiong7.txt", 8, err, sizeof err) == -1); /* only seven capitals */
        /* 三國鼎立 (7 seats), 春秋爭霸 and 楚漢相爭 (8 seats) */
        CHECK(map_load_grid(&m, "maps/sanguo7.txt", 7, err, sizeof err) == 0 && m.n == 22 && strcmp(m.title, "三國鼎立") == 0);
        CHECK(map_load_grid(&m, "maps/sanguo7.txt", 3, err, sizeof err) == 0 && m.type[3] == REGION_NEUTRAL);
        CHECK(map_load_grid(&m, "maps/chunqiu8.txt", 8, err, sizeof err) == 0 && m.n == 21 && m.nlabels > 0);
        CHECK(map_load_grid(&m, "maps/chuhan8.txt", 8, err, sizeof err) == 0 && m.n == 20);
        CHECK(map_load_grid(&m, "maps/chuhan8.txt", 2, err, sizeof err) == 0 && m.type[2] == REGION_NEUTRAL);
        CHECK(map_parse_grid(&m, "node 0 1 0 0\nnode 1 2 9 9\nriver 1 2\n", 2, err, sizeof err) == -1);
        CHECK(map_parse_grid(&m, "node 0 1 0 0\nnode 1 2 9 9\nlabel 5 5 50\n", 2, err, sizeof err) == -1); /* no text */
        CHECK(map_parse_grid(&m, "node 0 1 0 0\nnode 1 2 9 9\nnode 2 T 5 5\nbonus 0 3\nbonus 2 -9\n", 2, err, sizeof err) == -1);
        CHECK(map_parse_grid(&m, "node 0 1 0 0\nnode 1 2 9 9\nnode 2 T 5 5\nbonus 0 3\nbonus 2 2\n", 2, err, sizeof err) == 0 &&
              m.bonus[0] == 3 && m.bonus[2] == 2);
        /* per player count: those lines replace the plain ones for that count only */
        const char *pc = "node 0 1 0 0\nnode 1 2 9 9\nnode 2 3 5 5\nbonus 0 3\nbonus 1 4 2\nbonus 2 -2 3\n";
        CHECK(map_parse_grid(&m, pc, 2, err, sizeof err) == 0 && m.bonus[0] == 0 && m.bonus[1] == 4 && m.bonus[2] == 0);
        CHECK(map_parse_grid(&m, pc, 3, err, sizeof err) == 0 && m.bonus[0] == 0 && m.bonus[1] == 0 && m.bonus[2] == -2);
        CHECK(map_parse_grid(&m, "node 0 1 0 0\nnode 1 2 9 9\nbonus 0 3 9\n", 2, err, sizeof err) == -1);
        CHECK(map_parse_grid(&m, "node 0 1 0 0\nnode 1 2 9 9\nsea -200 0 1200 0 1200 900\n", 2, err, sizeof err) == 0);
    }

    Params p;
    params_short(&p, 6);
    CHECK(map_load_grid(&m, "maps/grid7.txt", 6, err, sizeof err) == 0);

    /* Two worlds fed the same input must stay identical (lockstep's core assumption). */
    static World a, b;
    static TickInput in;
    Events ev, ev2;
    memset(&in, 0, sizeof in);
    engine_init(&a, &m, &p, 42);
    engine_init(&b, &m, &p, 42);
    CHECK(a.region[0].owner == 0 && a.region[0].units[0] == p.start_units);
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

    /* Fingerprint covers alliances, RNG, offline flags and the object timer, so a
     * divergence there is caught the tick it happens. */
    engine_init(&a, &m, &p, 42);
    f0 = world_fingerprint(&a);
    b = a;
    b.alliance[0].used = true;
    b.alliance[0].leader = 1;
    CHECK(world_fingerprint(&b) != f0);
    b = a;
    rng_next(&b.rng);
    CHECK(world_fingerprint(&b) != f0);
    b = a;
    b.offline[3] = true;
    CHECK(world_fingerprint(&b) != f0);
    b = a;
    b.exposed_until[0]++;
    CHECK(world_fingerprint(&b) != f0);
    /* ...but not private data: a march's destination before reveal. */
    a.march[0].used = true;
    a.march[0].dest = -1;
    b = a;
    b.march[0].dest = 5;
    CHECK(world_fingerprint(&a) == world_fingerprint(&b));

    /* Invalid commands are dropped identically everywhere and never change the world. */
    engine_init(&a, &m, &p, 42);
    engine_init(&b, &m, &p, 42);
    static TickInput bad;
    memset(&bad, 0, sizeof bad);
    Cmd *c = bad.cmd[0];
    c[0].op = CMD_DEPART; c[0].u.depart.from = 0; c[0].u.depart.count = 99;  /* more than owned */
    c[1].op = CMD_DEPART; c[1].u.depart.from = 200; c[1].u.depart.count = 1; /* no such region */
    c[2].op = CMD_ALLOW;  c[2].u.allow.add = 1; c[2].u.allow.player = 0;     /* allow yourself */
    c[3].op = CMD_JOIN;   c[3].u.join.leader = 0; c[3].u.join.region = 0;      /* join yourself */
    c[4].op = CMD_LINE;   c[4].u.line.peer = 7;                                /* only 6 players */
    c[5].op = CMD_CARD;                                                        /* empty hand */
    c[6].op = CMD_REVEAL; c[6].u.reveal.depart_id = 9;                         /* unknown march */
    c[7].op = 0x7F;                                                            /* unknown op */
    bad.ncmd[0] = 8;
    bad.ncmd[1] = 200;                                                         /* count > MAX_CMDS */
    engine_step(&a, &m, &p, &bad, &ev);
    engine_step(&b, &m, &p, &in, &ev2);
    CHECK(memcmp(&a, &b, sizeof a) == 0);
    int invalid = 0;
    for (int i = 0; i < ev.n; i++)
        invalid += ev.ev[i].type == EV_INVALID_CMD;
    CHECK(invalid == 8 + MAX_CMDS); /* player 1's count of 200 is clamped to MAX_CMDS; op 0 is invalid */
    Cmd okc = {0};
    okc.op = CMD_DEPART; okc.u.depart.from = 0; okc.u.depart.count = 2; okc.u.depart.depart_id = 1;
    CHECK(engine_cmd_valid(&a, &m, &p, 0, &okc));
    CHECK(!engine_cmd_valid(&a, &m, &p, 1, &okc)); /* player 1 has nobody in region 0 */
    a.offline[0] = true;
    CHECK(!engine_cmd_valid(&a, &m, &p, 0, &okc));

    /* Rejoin (R7.4): an offline player's units stay put; went_online gives them back. */
    engine_init(&a, &m, &p, 42);
    static TickInput q;
    memset(&q, 0, sizeof q);
    while (a.tick < 5)
        engine_step(&a, &m, &p, &q, &ev);
    q.went_offline[1] = true;
    engine_step(&a, &m, &p, &q, &ev);
    q.went_offline[1] = false;
    CHECK(a.offline[1]);
    int hq1 = m.hq[1];
    while (a.tick < 20)
        engine_step(&a, &m, &p, &q, &ev);
    int kept = a.region[hq1].units[1];
    CHECK(kept >= 3);                          /* nobody took them while offline */
    b = a;
    q.went_online[1] = true;
    engine_step(&a, &m, &p, &q, &ev);
    engine_step(&b, &m, &p, &in, &ev2);
    q.went_online[1] = false;
    CHECK(!a.offline[1]);
    CHECK(b.offline[1]);
    CHECK(world_fingerprint(&a) != world_fingerprint(&b)); /* the comeback is public state */
    Cmd back = {0};
    back.op = CMD_DEPART; back.u.depart.from = (uint8_t)hq1; back.u.depart.count = 1; back.u.depart.depart_id = 1;
    q.cmd[1][0] = back;
    q.ncmd[1] = 1;
    engine_step(&a, &m, &p, &q, &ev);
    q.ncmd[1] = 0;
    int departed = 0, rejected = 0;
    for (int i = 0; i < ev.n; i++) {
        departed += ev.ev[i].type == EV_DEPART && ev.ev[i].a == 1;
        rejected += ev.ev[i].type == EV_INVALID_CMD && ev.ev[i].a == 1;
    }
    CHECK(departed == 1 && rejected == 0);

    /* Offline and online on the same tick: the comeback is cancelled, still offline. */
    engine_init(&a, &m, &p, 42);
    q.went_offline[1] = true;
    engine_step(&a, &m, &p, &q, &ev);
    q.went_online[1] = true;
    engine_step(&a, &m, &p, &q, &ev);
    CHECK(a.offline[1]);
    q.went_offline[1] = false;
    q.went_online[1] = false;

    /* ...and for a player who is online, the same: no change (cmdlog and replay read it so). */
    engine_init(&a, &m, &p, 42);
    q.went_offline[2] = true;
    q.went_online[2] = true;
    engine_step(&a, &m, &p, &q, &ev);
    CHECK(!a.offline[2]);
    q.went_offline[2] = false;
    q.went_online[2] = false;

    /* Extra edges for non-grid links; MAX_ADJ caps them. */
    CHECK(map_parse_grid(&m, "1 . .\n. . 2\nedge 0 5\n", 2, err, sizeof err) == 0);
    CHECK(map_adjacent(&m, 0, 5) && map_adjacent(&m, 5, 0) && m.nadj[0] == 3);
    CHECK(map_parse_grid(&m, "1 . .\n. . 2\nedge 0 9\n", 2, err, sizeof err) == -1);
    CHECK(map_parse_grid(&m, "1 . .\n. . 2\nedge 0\n", 2, err, sizeof err) == -1);
    CHECK(map_add_edge(&m, 1, 1) == -1);

    CHECK_DONE("test_engine");
}
