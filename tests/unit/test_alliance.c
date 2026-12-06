/* Alliance, defection, standoff and secret-line rules (R4, R5.4-R5.6, R6.4) on a 1x7 map:
 *   [0:HQ p0] [1] [2] [3:territory] [4] [5:HQ p2] [6:HQ p1]                                    */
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
    map_parse_grid(&m, "1 . . T . 3 2\n", 3, err, sizeof err);
    params_short(&p, 3);
    engine_init(&w, &m, &p, 1);
    for (int k = 0; k < 3; k++)
        w.region[m.hq[k]].units[k] = 0; /* place units by hand in each test */
    memset(&in, 0, sizeof in);
}

static Cmd *add(int k, uint8_t op)
{
    Cmd *c = &in.cmd[k][in.ncmd[k]++];
    memset(c, 0, sizeof *c);
    c->op = op;
    return c;
}
static void allow(int k, int who) { Cmd *c = add(k, CMD_ALLOW); c->u.allow.add = 1; c->u.allow.player = (uint8_t)who; }
static void join(int k, int leader, int r) { Cmd *c = add(k, CMD_JOIN); c->u.join.leader = (uint8_t)leader; c->u.join.region = (uint8_t)r; }
static void line(int k, int peer, int open) { Cmd *c = add(k, CMD_LINE); c->u.line.peer = (uint8_t)peer; c->u.line.open = (uint8_t)open; }
static void depart(int k, int from, int count, uint16_t id, int dest)
{
    Cmd *c = add(k, CMD_DEPART);
    c->u.depart.from = (uint8_t)from;
    c->u.depart.count = (uint16_t)count;
    c->u.depart.depart_id = id;
    uint8_t nonce[NONCE_LEN];
    memset(nonce, id, sizeof nonce);
    engine_commit((uint8_t)dest, nonce, id, c->u.depart.commit);
}
static void reveal(int k, uint16_t id, int dest)
{
    Cmd *c = add(k, CMD_REVEAL);
    c->u.reveal.depart_id = id;
    c->u.reveal.dest = (uint8_t)dest;
    memset(c->u.reveal.nonce, id, NONCE_LEN);
}
static void step(void)
{
    engine_step(&w, &m, &p, &in, &ev);
    memset(&in, 0, sizeof in);
}
static int count_events(int type)
{
    int n = 0;
    for (int i = 0; i < ev.n; i++)
        n += ev.ev[i].type == type;
    return n;
}
static void run_until(int32_t tick)
{
    while (w.tick < tick)
        step();
}

int main(void)
{
    /* R4.1 / R4.2 same-region join needs the leader's permission; joining ends the standoff */
    reset();
    w.region[3].units[0] = 2;
    w.region[3].units[1] = 3;
    w.region[3].standoff_since = 0;
    join(1, 0, 3);
    step();
    CHECK(engine_alliance_at(&w, 3, 1) < 0 && count_events(EV_JOIN) == 1 && ev.ev[0].value == 0);
    CHECK(w.region[3].standoff_since >= 0);
    allow(0, 1);
    join(1, 0, 3);
    step();
    int a = engine_alliance_at(&w, 3, 1);
    CHECK(a >= 0 && w.alliance[a].leader == 0 && engine_side_of(&w, 3, 1) == 0);
    CHECK(w.region[3].standoff_since == -1);

    /* R2.2 + R4.6: the alliance captures for its leader */
    run_until(w.tick + p.capture_ticks);
    CHECK(w.region[3].owner == 0);
    /* a teammate's territory never re-times */
    w.region[3].owner = 1;
    step();
    CHECK(w.region[3].timer_side == NO_PLAYER && w.region[3].owner == 1);

    /* R4.4 the leader moves 1 of 2; the member's units all go along; 1 stays behind alone */
    depart(0, 3, 1, 9, 2);
    step();
    CHECK(w.region[3].units[0] == 1 && w.region[3].units[1] == 0);
    CHECK(w.alliance[a].region == MARCHING);
    run_until(w.tick + p.march_ticks - 1);
    reveal(0, 9, 2);
    step();
    CHECK(w.region[2].units[0] == 1 && w.region[2].units[1] == 3);
    CHECK(engine_side_of(&w, 2, 1) == 0 && engine_alliance_at(&w, 3, 0) < 0);

    /* R5.3 + R5.4 + R5.5: alliance (p0 2, p1 3) against p2's 4. The alliance loses 4:
     * by units 4*2/5=1 and 4*3/5=2, the leftover 1 to the leader -> p0 0, p1 1.
     * Merit 10 * 4 * 4/5 = 32 points, shared 2:3 -> 12.80 and 19.20. p1 takes over (R4.5). */
    reset();
    w.region[2].units[0] = 2;
    w.region[2].units[1] = 3;
    a = 0;
    w.alliance[0].used = true;
    w.alliance[0].region = 2;
    w.alliance[0].leader = 0;
    w.alliance[0].members[0] = 1;
    w.alliance[0].nmembers = 1;
    w.region[3].units[2] = 4;
    depart(2, 3, 4, 5, 2);
    step();
    run_until(p.march_ticks);
    int64_t s0 = w.score[0], s1 = w.score[1];
    reveal(2, 5, 2);
    step();
    CHECK(w.region[2].units[0] == 0 && w.region[2].units[1] == 1 && w.region[2].units[2] == 0);
    CHECK(w.score[0] - s0 == 128 * p.merit_coeff && w.score[1] - s1 == 192 * p.merit_coeff); /* 〔戰功係數〕 x 4 x 4/5, split 2:3 */
    CHECK(engine_alliance_at(&w, 2, 1) < 0); /* one player left: no alliance */

    /* R4.7 defection: stays put, standoff begins, and the standoff times out into a fight */
    reset();
    w.region[3].units[0] = 4;
    w.region[3].units[1] = 2;
    allow(0, 1);
    step();
    join(1, 0, 3);
    step();
    CHECK(engine_alliance_at(&w, 3, 1) >= 0);
    add(1, CMD_DEFECT);
    step();
    CHECK(engine_alliance_at(&w, 3, 1) < 0 && w.region[3].units[1] == 2);
    CHECK(w.region[3].standoff_since >= 0 && count_events(EV_STANDOFF) == 1);
    run_until(w.region[3].standoff_since + p.standoff_ticks + 1);
    CHECK(w.region[3].units[0] == 2 && w.region[3].units[1] == 0);

    /* R5.6 / R5.1: in a standoff anyone present may order fire */
    reset();
    w.region[4].units[0] = 3;
    w.region[4].units[2] = 1;
    step();
    CHECK(w.region[4].standoff_since >= 0);
    Cmd *f = add(2, CMD_FIRE);
    f->u.fire.region = 4;
    step();
    CHECK(w.region[4].units[0] == 2 && w.region[4].units[2] == 0);

    /* R4.2 join on arrival: intent first, then march in peacefully; no fight */
    reset();
    w.region[3].units[0] = 2;
    w.region[2].units[1] = 2;
    allow(0, 1);
    join(1, 0, 3);
    depart(1, 2, 2, 4, 3);
    step();
    run_until(p.march_ticks);
    reveal(1, 4, 3);
    step();
    CHECK(w.region[3].units[0] == 2 && w.region[3].units[1] == 2 && count_events(EV_FIGHT) == 0);
    CHECK(engine_side_of(&w, 3, 1) == 0);

    /* R6.4 secret lines: one at a time, busy, hang up */
    reset();
    line(0, 1, 1);
    step();
    CHECK(w.line[0] == 1 && w.line[1] == 0);
    line(2, 0, 1);
    step();
    CHECK(w.line[2] == -1 && count_events(EV_LINE_BUSY) == 1);
    line(1, 0, 0);
    step();
    CHECK(w.line[0] == -1 && w.line[1] == -1);

    /* R2.7 / R6.6 intel cards: a file fills the hand up to the limit, a card use spends one */
    reset();
    w.region[4].units[2] = 1;
    w.region[4].object = OBJ_FILE;
    run_until(w.tick + p.file_ticks + 2);
    CHECK(w.hand_count[2] == 1 && w.region[4].object == OBJ_NONE);
    add(2, CMD_CARD);
    step();
    CHECK(w.hand_count[2] == 0 && count_events(EV_CARD_USED) == 1);
    add(2, CMD_CARD); /* empty hand: rejected identically everywhere */
    step();
    CHECK(w.hand_count[2] == 0 && count_events(EV_INVALID_CMD) == 1);
    w.hand_count[2] = (uint8_t)p.hand_max;
    w.region[4].object = OBJ_FILE;
    run_until(w.tick + p.file_ticks + 2);
    CHECK(w.hand_count[2] == p.hand_max && w.region[4].object == OBJ_FILE); /* full hand: no timing */

    CHECK_DONE("test_alliance");
}
