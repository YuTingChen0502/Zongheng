/* params.h - parameter table (design doc section 4)
 *
 * The design doc gives times in seconds; the engine only counts ticks.
 * All values are converted once here, so no rule code ever sees seconds.
 * Values are the doc's provisional numbers; change them here and in the doc. */
#ifndef ZH_PARAMS_H
#define ZH_PARAMS_H

#include <stdbool.h>
#include <stddef.h>

#define TICK_MS 250
#define TICKS_PER_SEC (1000 / TICK_MS)
#define SEC(x) ((x) * TICKS_PER_SEC)
#define CENTI 100 /* scores are stored in 0.01-point units (5.4) */

typedef struct {
    /* game (R1-R6) */
    int players;             /* R1.1 */
    int start_units;         /* R1.2: HQ starting units */
    int neutral_units;       /* R2.1: neutral castle garrison */
    int match_ticks;         /* R1.3 */
    int endgame_ticks;       /* R1.3 */
    int endgame_mult;        /* R1.3 */
    int territory_centi;     /* R2.4: points per castle per second, x100 */
    int spawn_interval;      /* R2.9: ticks per +1 unit per owned castle */
    int city_cap;            /* R2.9: per-castle auto-spawn unit cap */
    int march_ticks;         /* R3.2 */
    int merit_coeff;         /* R5.5 */
    int defect_expose_ticks; /* R4.7: spotlight duration after defecting */
    int hq_protect_ticks;    /* R2.10: no one else may enter a player's HQ before this tick */
    int hq_defense_pct;      /* R5.6: effective strength % for the original owner defending their HQ (100 = none) */
    int pass_defense_pct;    /* R2.11: effective strength % for whoever holds a pass (關隘) */
    int city_garrison;       /* R2.12: neutral garrison of a great city (重鎮) */
    int city_score_mult;     /* R2.12: a great city's points per second, x territory */
    int city_spawn_mult;     /* R2.12: a great city's spawn speed multiplier */
    int barracks_cap;        /* R2.13: a 兵營's auto-spawn unit cap (instead of city_cap) */
    int fort_defense_pct;    /* R2.13: effective strength % for whoever holds a 要塞 */
    int rich_score_mult;     /* R2.13: a 富庶 castle's points per second, x territory */
    int rich_garrison;       /* R2.13: neutral garrison of a 富庶 castle */
    int last_castle_mult;    /* R2.9: spawn speed multiplier when a player holds only 1 castle after opening protection */
    int ask_ticks;           /* R4.8: an unanswered request to join lapses after this */
    int idle_ticks;          /* R6.4 */
    int hand_max;            /* R6.6 */
    int watch_ticks;         /* R6.6 */
    int tap_ticks;           /* R6.6 */
    int noise_pct;           /* R6.6 */

    /* network (5.x) */
    int cmd_delay;           /* R7.1, ticks */
    int stall_report_ms;     /* 5.7 */
    int disconnect_ms;       /* 5.7 */
    int reconcile_ticks;     /* 5.8 */
    int countdown_ms;        /* 5.6 */
} Params;

void params_standard(Params *p, int players);
void params_short(Params *p, int players); /* demo version: same rules, shorter times */

/* ---- parameter files (zh-lab): "key = value" lines, '#' comments ----
 * Only the game fields (R1-R6) are listed; players and the network fields are not tunable.
 * Time fields are written in seconds (multiples of TICK_MS), scores in points (2 decimals). */
enum ParamKind { PF_TICKS, PF_COUNT, PF_CENTI, PF_PCT };

typedef struct {
    const char *key;   /* Params member name, used in files */
    const char *label; /* shown in the interface */
    size_t off;        /* offsetof(Params, member) */
    int kind;          /* enum ParamKind */
    int min, max;      /* stored units (ticks / count / CENTI / percent) */
    int step;          /* one +/- press, stored units */
    bool restart;      /* read only when a match starts */
} ParamField;

extern const ParamField params_fields[];
extern const int params_nfields;

int params_get(const Params *p, const ParamField *f);
void params_set(Params *p, const ParamField *f, int v); /* clamped to [min, max] */
/* The value as written in a file ("1.25", "3", "150.00"). */
void params_value_text(const Params *p, const ParamField *f, char *out, size_t len);
/* Every field as "key = value" lines; returns the length written (truncated to len - 1). */
int params_format(const Params *p, char *buf, size_t len);
/* Override fields of *p from text. On error *p is unchanged, err says where, returns -1. */
int params_parse(Params *p, const char *text, char *err, size_t errlen);

#endif
