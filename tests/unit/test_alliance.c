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
/* set a pact up directly (R4.1): a camp of two */
static void pact(int a, int b)
{
    w.allow[a] |= 1u << b;
    w.allow[b] |= 1u << a;
}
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
    /* R4.1 / R4.2 same-region join needs the leader's permission; refused join fights directly */
    reset();
    w.region[3].neutral_units = 0;
    w.region[3].units[0] = 2;
    w.region[3].units[1] = 3;
    join(1, 0, 3);
    step();
    /* R4.8: it becomes a request, but the two armies fight right away, so it lapses */
    CHECK(engine_alliance_at(&w, 3, 1) < 0 && count_events(EV_ASK) == 2 && w.ask_until[1] == 0);
    CHECK(count_events(EV_FIGHT) == 1 && w.region[3].units[1] == 1 && w.region[3].units[0] == 0);

    /* R4.8 request on the way: the leader allows it, the march joins on arrival */
    reset();
    w.region[3].neutral_units = 0;
    w.region[3].units[0] = 2;
    w.region[2].units[1] = 3;
    join(1, 0, 3);
    step();
    CHECK(count_events(EV_ASK) == 1 && engine_asking(&w, 1, 0) && w.intent[1].leader == 0);
    allow(0, 1);
    step();
    CHECK(!engine_asking(&w, 1, 0) && engine_allied(&w, 0, 1) && engine_allied(&w, 1, 0));
    depart(1, 2, 3, 21, 3);
    step();
    run_until(w.tick + p.march_ticks - 1);
    reveal(1, 21, 3);
    step();
    CHECK(engine_side_of(&w, 3, 1) == 0 && count_events(EV_FIGHT) == 0);

    /* R4.8 unanswered: lapses after 〔求盟時限〕; arriving later is an attack */
    reset();
    w.region[3].neutral_units = 0;
    w.region[3].units[0] = 2;
    w.region[2].units[1] = 3;
    int32_t asked = w.tick;
    join(1, 0, 3);
    step();
    run_until(asked + p.ask_ticks);
    step();
    CHECK(!engine_asking(&w, 1, 0) && w.ask_until[1] == 0 && w.intent[1].leader == NO_PLAYER && count_events(EV_ASK) == 1);

    /* R4.8 both ask each other: both are allowed, no answer needed */
    reset();
    w.region[3].units[0] = 2;
    w.region[2].units[1] = 3;
    join(1, 0, 3);
    step();
    join(0, 1, 2);
    step();
    CHECK(((w.allow[0] >> 1) & 1) && ((w.allow[1] >> 0) & 1) && !engine_asking(&w, 1, 0) && !engine_asking(&w, 0, 1));

    /* R4.8 granting without a request changes nothing */
    reset();
    allow(0, 1);
    step();
    CHECK(!engine_allied(&w, 0, 1));

    /* R4.1 one camp: 0+1 and then 1+2 makes 0 and 2 allies too; a defector leaves the whole camp */
    reset();
    pact(0, 1);
    w.region[3].units[2] = 1;
    w.region[2].units[1] = 1;
    join(2, 1, 2);
    step();
    allow(1, 2);
    step();
    CHECK(engine_allied(&w, 0, 2) && engine_allied(&w, 2, 0) && engine_allied(&w, 1, 2));
    add(1, CMD_DEFECT);
    step();
    CHECK(!engine_allied(&w, 0, 1) && !engine_allied(&w, 2, 1) && engine_allied(&w, 0, 2));

    /* R6.1 allies share sight: p1's castle and its neighbours show for p0 */
    reset();
    View sv;
    make_view(&w, &m, 0, &sv);
    CHECK(!sv.visible[6]);
    pact(0, 1);
    make_view(&w, &m, 0, &sv);
    CHECK(sv.visible[6] && sv.visible[5]);

    /* R4.2 allies in one castle are one side; the castle's owner leads it, and keeps it */
    reset();
    w.region[3].neutral_units = 0;
    w.region[3].owner = 1;
    w.region[3].units[0] = 3;
    w.region[3].units[1] = 2;
    pact(0, 1);
    step();
    int a = engine_alliance_at(&w, 3, 0);
    CHECK(a >= 0 && w.alliance[a].leader == 1 && engine_side_of(&w, 3, 0) == 1 && count_events(EV_FIGHT) == 0);
    CHECK(w.region[3].owner == 1);

    /* R4.4 everyone moves only their own units; an ally guarding a castle does not take it */
    depart(1, 3, 2, 9, 2);
    step();
    CHECK(w.region[3].units[0] == 3 && w.region[3].units[1] == 0);
    step();
    CHECK(w.region[3].owner == 1 && engine_alliance_at(&w, 3, 0) < 0);
    run_until(w.tick + p.march_ticks - 2);
    reveal(1, 9, 2);
    step();
    CHECK(w.region[2].units[1] == 2);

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

    /* R4.7 defection: immediate fight, 0 merit, and defector exposed to all */
    reset();
    w.region[3].neutral_units = 0;
    w.region[3].units[0] = 4;
    w.region[3].units[1] = 2;
    pact(0, 1);
    step();
    CHECK(engine_alliance_at(&w, 3, 1) >= 0);
    int64_t s0_before = w.score[0];
    add(1, CMD_DEFECT);
    step();
    CHECK(engine_alliance_at(&w, 3, 1) < 0);
    CHECK(w.region[3].units[0] == 2 && w.region[3].units[1] == 0);
    CHECK(count_events(EV_DEFECT) == 1 && count_events(EV_FIGHT) == 1);
    CHECK(w.score[0] == s0_before); /* defection fight yields 0 merit */
    CHECK(w.exposed_until[1] > w.tick);
    View dv;
    make_view(&w, &m, 2, &dv);
    CHECK(dv.spotlit[1]);

    /* R4.2 allies march into each other's castles peacefully; no fight */
    reset();
    w.region[3].neutral_units = 0;
    w.region[3].units[0] = 2;
    w.region[2].units[1] = 2;
    pact(0, 1);
    depart(1, 2, 2, 4, 3);
    step();
    run_until(p.march_ticks);
    reveal(1, 4, 3);
    step();
    CHECK(w.region[3].units[0] >= 2 && w.region[3].units[1] == 2 && count_events(EV_FIGHT) == 0);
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

    /* R6.6 intel cards: capture grants a card up to hand_max, CMD_CARD spends one */
    reset();
    w.region[3].neutral_units = 0;
    w.region[3].units[2] = 1;
    step();
    CHECK(w.hand_count[2] == 1 && w.region[3].owner == 2);
    add(2, CMD_CARD);
    step();
    CHECK(w.hand_count[2] == 0 && count_events(EV_CARD_USED) == 1);
    add(2, CMD_CARD); /* empty hand: rejected identically everywhere */
    step();
    CHECK(w.hand_count[2] == 0 && count_events(EV_INVALID_CMD) == 1);

    CHECK_DONE("test_alliance");
}
