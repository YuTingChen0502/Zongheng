/* Rule tests on a tiny 1x5 map:  [0:HQ p0] [1] [2:territory] [3] [4:HQ p1]  */
#include <string.h>

#include "check.h"
#include "engine.h"

static Map m;
static Params p;
static World w;
static TickInput in;
static Events ev;

static void reset(void)
{
    char err[64];
    map_parse_grid(&m, "1 . T . 2\n", 2, err, sizeof err);
    params_short(&p, 2);
    p.spawn_interval = SEC(100); /* disable auto-spawn during movement/combat tests */
    engine_init(&w, &m, &p, 1);
    memset(&in, 0, sizeof in);
}

static void add_depart(int k, int from, int count, uint16_t id, int dest)
{
    Cmd *c = &in.cmd[k][in.ncmd[k]++];
    memset(c, 0, sizeof *c);
    c->op = CMD_DEPART;
    c->u.depart.from = (uint8_t)from;
    c->u.depart.count = (uint16_t)count;
    c->u.depart.depart_id = id;
    uint8_t nonce[NONCE_LEN];
    memset(nonce, id, sizeof nonce);
    engine_commit((uint8_t)dest, nonce, id, c->u.depart.commit);
}

static void add_reveal(int k, uint16_t id, int dest, int nonce_byte)
{
    Cmd *c = &in.cmd[k][in.ncmd[k]++];
    memset(c, 0, sizeof *c);
    c->op = CMD_REVEAL;
    c->u.reveal.depart_id = id;
    c->u.reveal.dest = (uint8_t)dest;
    memset(c->u.reveal.nonce, nonce_byte, NONCE_LEN);
}

static void step(void)
{
    engine_step(&w, &m, &p, &in, &ev);
    memset(&in, 0, sizeof in);
}

static bool saw(int type)
{
    for (int i = 0; i < ev.n; i++)
        if (ev.ev[i].type == type)
            return true;
    return false;
}

/* depart at tick 0, step until the arrival tick, reveal (or not) on that tick */
static void march(int k, int from, int count, uint16_t id, int dest, int reveal_dest, int nonce_byte, bool reveal)
{
    add_depart(k, from, count, id, dest);
    step();
    while (w.tick < p.march_ticks)
        step();
    if (reveal)
        add_reveal(k, id, reveal_dest, nonce_byte);
    step();
}

int main(void)
{
    /* R3.2: units leave on the departure tick; R3.5: arrive where the reveal says */
    reset();
    add_depart(0, 0, 2, 7, 1);
    step();
    CHECK(w.region[0].units[0] == p.start_units - 2 && engine_total_units(&w, 0) == p.start_units);
    while (w.tick < p.march_ticks)
        step();
    CHECK(w.region[1].units[0] == 0); /* still marching */
    add_reveal(0, 7, 1, 7);
    step();
    CHECK(w.region[1].units[0] == 2 && w.region[0].units[0] == p.start_units - 2);

    /* R3.5 failed reveals return home: no reveal, wrong nonce, non-adjacent destination */
    reset();
    march(0, 0, 2, 3, 1, 1, 3, false);
    CHECK(w.region[0].units[0] == p.start_units && saw(EV_REVEAL_FAIL));
    reset();
    march(0, 0, 2, 3, 1, 1, 9, true); /* nonce does not match the commitment */
    CHECK(w.region[0].units[0] == p.start_units && w.region[1].units[0] == 0);
    reset();
    march(0, 0, 2, 3, 2, 2, 3, true); /* honest commitment, but region 2 is not adjacent to 0 */
    CHECK(w.region[0].units[0] == p.start_units && w.region[2].units[0] == 0);

    /* 遠征 helpers: a route may pass only through own castles, and ends at the target */
    reset();
    {
        uint8_t path[MAX_R];
        CHECK(engine_route(&w, &m, 0, 0, 1, path, MAX_R) == 1 && path[0] == 1);
        CHECK(engine_route(&w, &m, 0, 0, 2, path, MAX_R) == 0); /* castle 1 is not ours */
        CHECK(engine_reach(&w, &m, 0, 0) == (1u << 1));
        w.region[1].owner = 0;
        CHECK(engine_route(&w, &m, 0, 0, 2, path, MAX_R) == 2 && path[0] == 1 && path[1] == 2);
        CHECK(engine_route(&w, &m, 0, 0, 3, path, MAX_R) == 0);
        CHECK(engine_reach(&w, &m, 0, 0) == ((1u << 1) | (1u << 2)));
        CHECK(engine_route(&w, &m, 1, 0, 2, path, MAX_R) == 0); /* someone else's castles are no road */
    }

    /* Two departures in one tick cannot spend the same units */
    reset();
    add_depart(0, 0, p.start_units, 1, 1);
    add_depart(0, 0, 1, 2, 1);
    step();
    CHECK(w.region[0].units[0] == 0 && engine_total_units(&w, 0) == p.start_units && saw(EV_INVALID_CMD));

    /* R5.3 + R5.5: 5 attack 3 -> 2 survive; merit = 〔戰功係數〕 * 3 * min(1, 3/5) points */
    reset();
    w.region[2].neutral_units = 0;
    w.region[1].units[0] = 5;
    w.region[2].units[1] = 3;
    march(0, 1, 5, 4, 2, 2, 4, true);
    CHECK(w.region[2].units[0] == 2 && w.region[2].units[1] == 0);
    CHECK(w.score[0] == (int64_t)p.merit_coeff * 3 * 3 * CENTI / 5 + (w.tick / TICKS_PER_SEC) * p.territory_centi);
    CHECK(saw(EV_FIGHT));

    /* bigger enemy: merit = 10 * e when e >= s; equal sides wipe each other out, no merit */
    reset();
    w.region[1].units[0] = 2;
    w.region[2].units[1] = 2;
    int64_t before = w.score[0];
    march(0, 1, 2, 5, 2, 2, 5, true);
    CHECK(w.region[2].units[0] == 0 && w.region[2].units[1] == 0);
    CHECK(w.score[0] - before == (int64_t)(w.tick / TICKS_PER_SEC) * p.territory_centi);

    /* R2.2 + R6.6: defeat neutral garrison -> instant capture + intel card (capped at hand_max) */
    reset();
    CHECK(w.region[2].neutral_units == p.neutral_units && w.region[2].owner == NO_PLAYER);
    w.region[1].units[0] = p.neutral_units + 3;
    march(0, 1, p.neutral_units + 3, 6, 2, 2, 6, true);
    CHECK(w.region[2].neutral_units == 0 && w.region[2].units[0] == 3);
    CHECK(w.region[2].owner == 0 && saw(EV_CAPTURE) && w.hand_count[0] == 1);

    /* R2.9 per-castle spawn up to city_cap */
    reset();
    p.spawn_interval = SEC(4);
    int u0 = w.region[0].units[0];
    for (int t = 0; t < p.spawn_interval; t++)
        step();
    CHECK(w.region[0].units[0] == u0 + 1 && saw(EV_REFILL));
    w.region[0].units[0] = (uint16_t)p.city_cap;
    for (int t = 0; t < p.spawn_interval; t++)
        step();
    CHECK(w.region[0].units[0] == p.city_cap);

    /* R1.5 / R1.4 elimination when 0 castles and 0 units; match ends when 1 player remains */
    reset();
    w.region[4].owner = NO_PLAYER;
    w.region[4].units[1] = 0;
    step();
    CHECK(w.eliminated[1] && saw(EV_ELIMINATED) && engine_match_over(&w, &p));

    /* R2.10 opening protection: a march into someone else's HQ before hq_protect_ticks turns back */
    reset();
    w.region[3].units[0] = 9;
    CHECK(engine_hq_protected(&w, &m, &p, 4) == 1 && engine_hq_protected(&w, &m, &p, 0) == 0);
    CHECK(engine_hq_protected(&w, &m, &p, 3) == NO_PLAYER);
    march(0, 3, 9, 30, 4, 4, 30, true);
    CHECK(saw(EV_HQ_BLOCKED) && !saw(EV_FIGHT));
    CHECK(w.region[3].units[0] == 9 && w.region[4].units[0] == 0 && w.region[4].owner == 1);
    CHECK(w.region[4].units[1] == p.start_units);

    /* ... the owner may come home, and someone the owner lets in may join (R4.2) */
    reset();
    w.region[3].units[0] = 2;
    w.allow[1] = 1u << 0;
    w.intent[0].region = 4;
    w.intent[0].leader = 1;
    march(0, 3, 2, 31, 4, 4, 31, true);
    CHECK(!saw(EV_HQ_BLOCKED) && !saw(EV_FIGHT) && w.region[4].units[0] == 2);
    CHECK(engine_alliance_at(&w, 4, 0) >= 0);

    /* ... and once it runs out, the HQ can be attacked, with hq_defense_pct bonus for the original owner */
    reset();
    p.hq_protect_ticks = p.march_ticks; /* over by the time the march lands */
    w.region[3].units[0] = 6;           /* 6 vs 6 at 150% HQ defense -> defender wins with 2 left */
    march(0, 3, 6, 32, 4, 4, 32, true);
    CHECK(!saw(EV_HQ_BLOCKED) && saw(EV_FIGHT) && w.region[4].owner == 1);
    CHECK(w.region[4].units[0] == 0 && w.region[4].units[1] == 2);

    /* overwhelming the HQ defense captures it; a captured HQ is no longer protected or boosted */
    reset();
    p.hq_protect_ticks = p.march_ticks;
    w.region[3].units[0] = 10;          /* 1000 vs 6*150=900 -> attacker wins with 1 left */
    march(0, 3, 10, 33, 4, 4, 33, true);
    CHECK(!saw(EV_HQ_BLOCKED) && saw(EV_FIGHT) && w.region[4].owner == 0);
    CHECK(w.region[4].units[0] == 1 && w.region[4].units[1] == 0);
    CHECK(engine_hq_protected(&w, &m, &p, 4) == NO_PLAYER);

    /* a captured HQ is no longer protected, even early */
    reset();
    w.region[4].owner = 0;
    CHECK(engine_hq_protected(&w, &m, &p, 4) == NO_PLAYER);

    /* R2.9 last-castle boost: after opening protection, a player with only 1 castle spawns faster */
    reset();
    p.spawn_interval = SEC(6);
    p.hq_protect_ticks = 0;
    p.last_castle_mult = 2;
    w.region[2].owner = 0; /* player 0 has 2 castles; player 1 has only 1 castle */
    int p0_hq = w.region[0].units[0], p1_hq = w.region[4].units[1];
    for (int t = 0; t < p.spawn_interval / 2; t++)
        step();
    CHECK(w.region[0].units[0] == p0_hq && w.region[4].units[1] == p1_hq + 1);
    for (int t = 0; t < p.spawn_interval / 2; t++)
        step();
    CHECK(w.region[0].units[0] == p0_hq + 1 && w.region[4].units[1] == p1_hq + 2);

    /* R2.11 pass: the neutral garrison holds at pass_defense_pct (4 x 150% = 6 attackers' worth) */
    reset();
    m.kind[2] = KIND_PASS;
    w.region[1].units[0] = 6;
    march(0, 1, 6, 40, 2, 2, 40, true);
    CHECK(saw(EV_FIGHT) && w.region[2].owner == NO_PLAYER && w.region[2].units[0] == 0);
    reset();
    m.kind[2] = KIND_PASS;
    w.region[1].units[0] = 7; /* 700 vs 600: the attacker loses 6 and takes the pass */
    march(0, 1, 7, 41, 2, 2, 41, true);
    CHECK(w.region[2].owner == 0 && w.region[2].units[0] == 1 && w.region[2].neutral_units == 0);

    /* ... and so does a player who owns it: 5 attackers (500) against 4 holders (600) */
    reset();
    m.kind[2] = KIND_PASS;
    w.region[2].neutral_units = 0;
    w.region[2].owner = 1;
    w.region[2].units[1] = 4;
    w.region[1].units[0] = 5;
    march(0, 1, 5, 42, 2, 2, 42, true);
    CHECK(w.region[2].owner == 1 && w.region[2].units[0] == 0 && w.region[2].units[1] == 1);

    /* R2.12 great city: bigger garrison, city_score_mult points per second, city_spawn_mult faster spawn */
    {
        char err[64];
        map_parse_grid(&m, "1 . T . 2\n", 2, err, sizeof err);
        m.kind[2] = KIND_CITY;
        params_short(&p, 2);
        p.spawn_interval = SEC(100);
        engine_init(&w, &m, &p, 1);
        memset(&in, 0, sizeof in);
        CHECK(w.region[2].neutral_units == p.city_garrison && p.city_garrison > p.neutral_units);
        w.region[2].neutral_units = 0;
        w.region[2].owner = 0;
        int64_t s0 = w.score[0], s1 = w.score[1];
        for (int t = 0; t < TICKS_PER_SEC; t++)
            step();
        CHECK(w.score[1] - s1 == p.territory_centi);
        CHECK(w.score[0] - s0 == p.territory_centi * (1 + p.city_score_mult));
        p.spawn_interval = SEC(6);
        p.hq_protect_ticks = 1 << 20; /* no last-castle boost */
        w.region[2].units[0] = 1;
        int hq0 = w.region[0].units[0];
        while ((w.tick + 1) % (p.spawn_interval / p.city_spawn_mult) != 0)
            step();
        step();
        CHECK(w.region[2].units[0] == 2 && w.region[0].units[0] == hq0 + ((w.tick % p.spawn_interval) == 0));
    }

    /* R2.13 specialties, only on an ordinary neutral castle */
    {
        char err[96];
        CHECK(map_parse_grid(&m, "1 . T . 2\ntrait 2 要塞\n", 2, err, sizeof err) == 0 && m.trait[2] == TRAIT_FORT);
        CHECK(map_parse_grid(&m, "1 . T . 2\ntrait 2 rich\n", 2, err, sizeof err) == 0 && m.trait[2] == TRAIT_RICH);
        CHECK(map_parse_grid(&m, "1 . T . 2\ntrait 0 兵營\n", 2, err, sizeof err) < 0);  /* an HQ */
        CHECK(map_parse_grid(&m, "1 . T . 2\ntrait 2 糧倉\n", 2, err, sizeof err) < 0);  /* no such specialty */
        CHECK(map_parse_grid(&m, "node 0 1 0 0\nnode 1 2 1000 0\nnode 2 P 500 0\nedge 0 2\nedge 1 2\n"
                             "trait 2 要塞\n", 2, err, sizeof err) < 0); /* a pass */
        CHECK(map_parse_grid(&m, "node 0 1 0 0\nnode 1 2 1000 0\nnode 2 3 500 0\nedge 0 2\nedge 1 2\n"
                             "trait 2 要塞\n", 2, err, sizeof err) < 0); /* a capital, even left neutral */
        CHECK(strcmp(map_trait_name(TRAIT_BARRACKS), "兵營") == 0 && map_trait_name(TRAIT_NONE)[0] == '\0');
    }

    /* 要塞: the neutral garrison holds at fort_defense_pct (4 x 125% = 5 attackers' worth) */
    reset();
    m.trait[2] = TRAIT_FORT;
    w.region[1].units[0] = 5;
    march(0, 1, 5, 50, 2, 2, 50, true);
    CHECK(saw(EV_FIGHT) && w.region[2].owner == NO_PLAYER && w.region[2].units[0] == 0);
    reset();
    m.trait[2] = TRAIT_FORT;
    w.region[1].units[0] = 6; /* 600 vs 500: the attacker loses 5 and takes the fort */
    march(0, 1, 6, 51, 2, 2, 51, true);
    CHECK(w.region[2].owner == 0 && w.region[2].units[0] == 1 && w.region[2].neutral_units == 0);
    /* ... and so does a player who owns it: 5 attackers (500) against 4 holders (500), both wiped out */
    reset();
    m.trait[2] = TRAIT_FORT;
    w.region[2].neutral_units = 0;
    w.region[2].owner = 1;
    w.region[2].units[1] = 4;
    w.region[1].units[0] = 5;
    march(0, 1, 5, 52, 2, 2, 52, true);
    CHECK(w.region[2].owner == 1 && w.region[2].units[0] == 0 && w.region[2].units[1] == 0);

    /* 富庶: a bigger garrison and rich_score_mult points per second */
    {
        char err[64];
        map_parse_grid(&m, "1 . T . 2\ntrait 2 富庶\n", 2, err, sizeof err);
        params_short(&p, 2);
        p.spawn_interval = SEC(100);
        engine_init(&w, &m, &p, 1);
        memset(&in, 0, sizeof in);
        CHECK(w.region[2].neutral_units == p.rich_garrison && p.rich_garrison > p.neutral_units);
        w.region[2].neutral_units = 0;
        w.region[2].owner = 0;
        int64_t s0 = w.score[0], s1 = w.score[1];
        for (int t = 0; t < TICKS_PER_SEC; t++)
            step();
        CHECK(w.score[1] - s1 == p.territory_centi);
        CHECK(w.score[0] - s0 == p.territory_centi * (1 + p.rich_score_mult));
    }

    /* 兵營: spawns at the usual pace but keeps on past city_cap, up to barracks_cap */
    {
        char err[64];
        map_parse_grid(&m, "1 . T . 2\ntrait 2 兵營\n", 2, err, sizeof err);
        params_short(&p, 2);
        p.hq_protect_ticks = 1 << 20; /* no last-castle boost */
        engine_init(&w, &m, &p, 1);
        memset(&in, 0, sizeof in);
        w.region[2].neutral_units = 0;
        w.region[2].owner = 0;
        w.region[2].units[0] = 1;
        while ((w.tick + 1) % p.spawn_interval != 0)
            step();
        step();
        CHECK(w.region[2].units[0] == 2);
        w.region[2].units[0] = (uint16_t)p.city_cap;
        for (int t = 0; t < p.spawn_interval; t++)
            step();
        CHECK(w.region[2].units[0] > p.city_cap);
        w.region[2].units[0] = (uint16_t)p.barracks_cap;
        for (int t = 0; t < p.spawn_interval; t++)
            step();
        CHECK(w.region[2].units[0] == p.barracks_cap);
        CHECK(engine_unit_cap(&m, &p, 0) == p.city_cap && engine_hold_pct(&m, &p, 2) == 100);
    }

    CHECK_DONE("test_rules");
}
