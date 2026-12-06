#include "params.h"

#include <string.h>

static void common_net(Params *p)
{
    p->cmd_delay = 2;
    p->stall_report_ms = 1500;
    p->disconnect_ms = 3000;
    p->reconcile_ticks = 20;
    p->countdown_ms = 3000;
}

void params_standard(Params *p, int players)
{
    memset(p, 0, sizeof *p);
    p->players = players;
    p->start_units = 3;
    p->match_ticks = SEC(15 * 60);
    p->endgame_ticks = SEC(3 * 60);
    p->endgame_mult = 2;
    p->capture_ticks = SEC(10);
    p->territory_centi = 1 * CENTI;
    p->object_interval = SEC(20);
    p->ratio_recruit = 2;
    p->ratio_file = 1;
    p->max_objects = 5;
    p->recruit_ticks = SEC(8);
    p->recruit_units = 2;
    p->file_ticks = SEC(3);
    p->refill_interval = SEC(20);
    p->hq_floor = 3;
    p->march_ticks = SEC(10);
    p->standoff_ticks = SEC(15);
    p->merit_coeff = 30;
    p->idle_ticks = SEC(30);
    p->hand_max = 2;
    p->watch_ticks = SEC(20);
    p->tap_ticks = SEC(60);
    p->noise_pct = 50;
    p->mission_centi = 450 * CENTI;
    common_net(p);
}

void params_short(Params *p, int players)
{
    memset(p, 0, sizeof *p);
    p->players = players;
    p->start_units = 3;
    p->match_ticks = SEC(5 * 60);
    p->endgame_ticks = SEC(90);
    p->endgame_mult = 2;
    p->capture_ticks = SEC(5);
    p->territory_centi = 1 * CENTI;
    p->object_interval = SEC(10);
    p->ratio_recruit = 2;
    p->ratio_file = 1;
    p->max_objects = 5;
    p->recruit_ticks = SEC(4);
    p->recruit_units = 2;
    p->file_ticks = SEC(2);
    p->refill_interval = SEC(10);
    p->hq_floor = 3;
    p->march_ticks = SEC(5);
    p->standoff_ticks = SEC(10);
    p->merit_coeff = 30;
    p->idle_ticks = SEC(30);
    p->hand_max = 2;
    p->watch_ticks = SEC(15);
    p->tap_ticks = SEC(30);
    p->noise_pct = 50;
    p->mission_centi = 150 * CENTI;
    common_net(p);
}
