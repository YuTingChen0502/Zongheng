/* test_cmdlog.c - a match's command history with offline/online marks (rejoin, R7.4) */
#include <string.h>

#include "check.h"
#include "cmdlog.h"
#include "engine.h"

static Map m;
static Params p;

/* Every player's (empty) commands for ticks [from, to), except those in `skip`. */
static void fill(CmdLog *c, int32_t from, int32_t to, uint32_t skip)
{
    for (int32_t t = from; t < to; t++)
        for (int k = 0; k < 2; k++)
            if (!(skip >> k & 1))
                cmdlog_set_cmds(c, t, k, NULL, 0);
}

int main(void)
{
    char err[128];
    CHECK(map_load_grid(&m, "maps/grid7.txt", 2, err, sizeof err) == 0);
    params_short(&p, 2);
    const int d = p.cmd_delay;
    static World w, h;
    static TickInput in, hand;
    Events ev;

    /* input_waits_for_missing: the first ticks need nobody; from cmd_delay on, everyone */
    CmdLog *c = cmdlog_new(2, 100, d);
    CHECK(c != NULL);
    engine_init(&w, &m, &p, 1);
    for (int32_t t = 0; t < d; t++) {
        CHECK(cmdlog_input(c, &w, t, &in) == -1);
        engine_step(&w, &m, &p, &in, &ev);
    }
    CHECK(cmdlog_input(c, &w, d, &in) == 0);
    CHECK(cmdlog_set_cmds(c, d, 0, NULL, 0) == 0);
    CHECK(cmdlog_input(c, &w, d, &in) == 1);
    CHECK(cmdlog_set_cmds(c, d, 1, NULL, 0) == 0);
    CHECK(cmdlog_input(c, &w, d, &in) == -1);
    CHECK(cmdlog_set_cmds(c, d, 1, NULL, 0) == 0);  /* duplicate: ignored */
    CHECK(cmdlog_set_cmds(c, 100, 1, NULL, 0) == 1); /* past the end */
    CHECK(cmdlog_set_cmds(c, 5, 2, NULL, 0) == 1);   /* no such player */
    cmdlog_free(c);

    /* offline_player_not_needed, then online_mark_needs_player_again */
    c = cmdlog_new(2, 100, d);
    engine_init(&w, &m, &p, 1);
    fill(c, 0, 4, 0);
    fill(c, 4, 30, 2);
    cmdlog_set_offline(c, 1, 4);
    for (int32_t t = 0; t < 10; t++) {
        CHECK(cmdlog_input(c, &w, t, &in) == -1);
        CHECK(in.went_offline[1] == (t == 4));
        engine_step(&w, &m, &p, &in, &ev);
    }
    CHECK(w.offline[1]);
    CHECK(cmdlog_was_offline(c, 1) && !cmdlog_was_offline(c, 0));
    cmdlog_set_online(c, 1, 10);
    CHECK(cmdlog_mark(c, 1, 10, true) && !cmdlog_mark(c, 1, 10, false) && cmdlog_mark(c, 1, 4, false));
    CHECK(cmdlog_input(c, &w, 10, &in) == 1); /* back: its commands are needed again */
    fill(c, 10, 30, 1);
    CHECK(cmdlog_input(c, &w, 10, &in) == -1 && in.went_online[1] && !in.went_offline[1]);
    engine_step(&w, &m, &p, &in, &ev);
    CHECK(!w.offline[1]);
    cmdlog_free(c);

    /* drop_rejoin_twice: the log gives exactly the inputs a live client would have built. Player 1
     * has a command recorded on every tick; while offline it must not reach the input. */
    c = cmdlog_new(2, 100, d);
    Cmd defect;
    memset(&defect, 0, sizeof defect);
    defect.op = CMD_DEFECT;
    for (int32_t t = 0; t < 25; t++) {
        cmdlog_set_cmds(c, t, 0, NULL, 0);
        cmdlog_set_cmds(c, t, 1, &defect, 1);
    }
    cmdlog_set_offline(c, 1, 4);
    cmdlog_set_online(c, 1, 10);
    cmdlog_set_offline(c, 1, 15);
    cmdlog_set_online(c, 1, 20);
    engine_init(&w, &m, &p, 1);
    engine_init(&h, &m, &p, 1);
    for (int32_t t = 0; t < 25; t++) {
        bool off = (t >= 4 && t < 10) || (t >= 15 && t < 20);
        CHECK(cmdlog_input(c, &w, t, &in) == -1);
        CHECK(in.ncmd[1] == (t >= d && !off ? 1 : 0));
        engine_step(&w, &m, &p, &in, &ev);
        memset(&hand, 0, sizeof hand);
        hand.went_offline[1] = t == 4 || t == 15;
        hand.went_online[1] = t == 10 || t == 20;
        if (t >= d && !off) {
            hand.cmd[1][0] = defect;
            hand.ncmd[1] = 1;
        }
        engine_step(&h, &m, &p, &hand, &ev);
        CHECK(w.offline[1] == ((t >= 4 && t < 10) || (t >= 15 && t < 20)));
    }
    CHECK(world_fingerprint(&w) == world_fingerprint(&h));
    cmdlog_free(c);

    /* same_tick_marks_cancel: offline and online on one tick leave the player offline */
    c = cmdlog_new(2, 100, d);
    fill(c, 0, 4, 0);
    fill(c, 4, 20, 2);
    cmdlog_set_offline(c, 1, 4);
    cmdlog_set_offline(c, 1, 10);
    cmdlog_set_online(c, 1, 10);
    engine_init(&w, &m, &p, 1);
    for (int32_t t = 0; t < 12; t++) {
        CHECK(cmdlog_input(c, &w, t, &in) == -1); /* player 1 never needed from tick 4 */
        engine_step(&w, &m, &p, &in, &ev);
    }
    CHECK(w.offline[1]);
    cmdlog_free(c);

    /* add_record_kinds: what the .zhlog file and MSG_CMD_LOG carry */
    c = cmdlog_new(2, 100, d);
    Cmd one[1];
    memset(one, 0, sizeof one);
    one[0].op = CMD_DEFECT;
    uint8_t pay[64];
    int pl = proto_encode_tick(pay, sizeof pay, 7, one, 1);
    CHECK(cmdlog_add_record(c, 7, 0, pay, (uint16_t)pl) == 0);
    CHECK(cmdlog_add_record(c, 8, 0, pay, (uint16_t)pl) == 1);  /* payload says tick 7 */
    CHECK(cmdlog_add_record(c, 7, 7, pay, (uint16_t)pl) == 1);  /* player 7 in a 2-player log */
    CHECK(cmdlog_add_record(c, 7, 1, pay, 3) == 1);             /* garbage payload */
    pl = proto_encode_tick(pay, sizeof pay, 100, one, 1);
    CHECK(cmdlog_add_record(c, 100, 1, pay, (uint16_t)pl) == 1); /* past the end */
    CHECK(cmdlog_add_record(c, 30, LOG_OFFLINE | 1, NULL, 0) == 0);
    CHECK(cmdlog_add_record(c, 40, LOG_ONLINE | 1, NULL, 0) == 0);
    CHECK(cmdlog_add_record(c, 40, LOG_ONLINE | 6, NULL, 0) == 1); /* no such player */
    CHECK(cmdlog_mark(c, 1, 30, false) && cmdlog_mark(c, 1, 40, true));
    engine_init(&w, &m, &p, 1);
    memset(&in, 0, sizeof in);
    while (w.tick < 7)
        engine_step(&w, &m, &p, &in, &ev);
    CHECK(cmdlog_input(c, &w, 7, &in) == 1 && in.ncmd[0] == 1 && in.cmd[0][0].op == CMD_DEFECT);
    cmdlog_free(c);

    CHECK_DONE("test_cmdlog");
}
