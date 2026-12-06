/* params.h - parameter table (design doc section 4)
 *
 * The design doc gives times in seconds; the engine only counts ticks.
 * All values are converted once here, so no rule code ever sees seconds.
 * Values are the doc's provisional numbers; change them here and in the doc. */
#ifndef ZH_PARAMS_H
#define ZH_PARAMS_H

#define TICK_MS 250
#define TICKS_PER_SEC (1000 / TICK_MS)
#define SEC(x) ((x) * TICKS_PER_SEC)
#define CENTI 100 /* scores are stored in 0.01-point units (5.4) */

typedef struct {
    /* game (R1-R6) */
    int players;            /* R1.1 */
    int start_units;        /* R1.2 */
    int match_ticks;        /* R1.3 */
    int endgame_ticks;      /* R1.3 */
    int endgame_mult;       /* R1.3 */
    int capture_ticks;      /* R2.2 */
    int territory_centi;    /* R2.4: points per second, x100 */
    int object_interval;    /* R2.5, ticks */
    int ratio_recruit;      /* R2.5 */
    int ratio_file;         /* R2.5 */
    int max_objects;        /* R2.5 */
    int recruit_ticks;      /* R2.6 */
    int recruit_units;      /* R2.6 */
    int file_ticks;         /* R2.7 */
    int refill_interval;    /* R2.9, ticks */
    int hq_floor;           /* R2.9 */
    int march_ticks;        /* R3.2 */
    int standoff_ticks;     /* R5.1 */
    int merit_coeff;        /* R5.5 */
    int idle_ticks;         /* R6.4 */
    int hand_max;           /* R6.6 */
    int watch_ticks;        /* R6.6 */
    int tap_ticks;          /* R6.6 */
    int noise_pct;          /* R6.6 */
    int mission_centi;      /* R1.6: secret-mission bonus, x100 */

    /* network (5.x) */
    int cmd_delay;          /* R7.1, ticks */
    int stall_report_ms;    /* 5.7 */
    int disconnect_ms;      /* 5.7 */
    int reconcile_ticks;    /* 5.8 */
    int countdown_ms;       /* 5.6 */
} Params;

void params_standard(Params *p, int players);
void params_short(Params *p, int players); /* demo version: same rules, shorter times */

#endif
