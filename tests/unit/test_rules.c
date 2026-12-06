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
    CHECK(w.region[0].units[0] == 1 && engine_total_units(&w, 0) == 3);
    while (w.tick < p.march_ticks)
        step();
    CHECK(w.region[1].units[0] == 0); /* still marching */
    add_reveal(0, 7, 1, 7);
    step();
    CHECK(w.region[1].units[0] == 2 && w.region[0].units[0] == 1);

    /* R3.5 failed reveals return home: no reveal, wrong nonce, non-adjacent destination */
    reset();
    march(0, 0, 2, 3, 1, 1, 3, false);
    CHECK(w.region[0].units[0] == 3 && saw(EV_REVEAL_FAIL));
    reset();
    march(0, 0, 2, 3, 1, 1, 9, true); /* nonce does not match the commitment */
    CHECK(w.region[0].units[0] == 3 && w.region[1].units[0] == 0);
    reset();
    march(0, 0, 2, 3, 2, 2, 3, true); /* honest commitment, but region 2 is not adjacent to 0 */
    CHECK(w.region[0].units[0] == 3 && w.region[2].units[0] == 0);

    /* Two departures in one tick cannot spend the same units */
    reset();
    add_depart(0, 0, 3, 1, 1);
    add_depart(0, 0, 1, 2, 1);
    step();
    CHECK(w.region[0].units[0] == 0 && engine_total_units(&w, 0) == 3 && saw(EV_INVALID_CMD));

    /* R5.3 + R5.5: 5 attack 3 -> 2 survive; merit = 〔戰功係數〕 * 3 * min(1, 3/5) points */
    reset();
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

    /* R2.2 capture after capture_ticks of sole occupation; R2.8 pause while contested */
    reset();
    w.region[2].units[0] = 1;
    for (int t = 0; t < p.capture_ticks - 1; t++)
        step();
    CHECK(w.region[2].owner == NO_PLAYER && w.region[2].timer_ticks == p.capture_ticks - 1);
    step();
    CHECK(w.region[2].owner == 0 && saw(EV_CAPTURE));
    w.region[2].units[1] = 1;              /* p1 arrives (set by hand): contested */
    w.region[2].standoff_since = w.tick;   /* avoid the standoff timeout during this check */
    step();
    CHECK(w.region[2].timer_side == NO_PLAYER && w.region[2].owner == 0);
    w.region[2].units[0] = 0;              /* p0 leaves: p1 alone starts timing, owner alerted */
    step();
    CHECK(w.region[2].timer_side == 1 && saw(EV_ALERT));

    /* R2.6 recruit: sole occupation of a 人手 for recruit_ticks adds recruit_units */
    reset();
    w.region[1].object = OBJ_RECRUIT;
    w.region[1].units[0] = 1;
    for (int t = 0; t < p.recruit_ticks; t++)
        step();
    CHECK(w.region[1].units[0] == 1 + p.recruit_units && w.region[1].object == OBJ_NONE);

    /* R2.7 file: adds a card unless the hand is full */
    reset();
    w.region[3].object = OBJ_FILE;
    w.region[3].units[1] = 1;
    w.hand_count[1] = (uint8_t)p.hand_max;
    for (int t = 0; t < p.file_ticks + 2; t++)
        step();
    CHECK(w.region[3].object == OBJ_FILE && w.hand_count[1] == p.hand_max);
    w.hand_count[1] = 0;
    for (int t = 0; t < p.file_ticks; t++)
        step();
    CHECK(w.region[3].object == OBJ_NONE && w.hand_count[1] == 1);

    /* R2.9 refill: a wiped-out player gets a unit back at the HQ */
    reset();
    w.region[0].units[0] = 0;
    for (int t = 0; t < p.refill_interval; t++)
        step();
    CHECK(w.region[0].units[0] == 1 && saw(EV_REFILL));

    /* R2.5 spawn: only on empty general regions, deterministic for a seed */
    reset();
    for (int t = 0; t < p.object_interval; t++)
        step();
    int objs = 0;
    for (int r = 0; r < m.n; r++)
        if (w.region[r].object) {
            objs++;
            CHECK(m.type[r] == REGION_GENERAL && r != 0 && r != 4);
        }
    CHECK(objs == 1);
    static World w2;
    engine_init(&w2, &m, &p, 1);
    memset(&in, 0, sizeof in);
    for (int t = 0; t < p.object_interval; t++)
        engine_step(&w2, &m, &p, &in, &ev);
    CHECK(world_fingerprint(&w2) == world_fingerprint(&w));

    CHECK_DONE("test_rules");
}
