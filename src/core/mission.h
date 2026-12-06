/* mission.h - secret missions (R1.6, P1)
 *
 * The server deals every player one mission when the match starts and tells only that player
 * (5.5: like card kinds, missions never touch the shared World or its seed). At the end the
 * server reveals all of them, and every program checks them against the same final world with
 * mission_done(), so all agree on who gets the bonus. The bonus is added to the final ranking
 * only; World.score and the fingerprint stay as they were.
 */
#ifndef ZH_MISSION_H
#define ZH_MISSION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "engine.h"
#include "rng.h"

enum MissionKind {
    MISSION_NONE = 0,
    MISSION_HOLD = 1,  /* own territory `arg` at the end */
    MISSION_AHEAD = 2, /* end with more points than player `arg` */
    MISSION_WIDE = 3,  /* own at least `arg` territories (HQs count) at the end */
    MISSION_ALLY = 4,  /* end in an alliance (leader with a member, or a member) */
    MISSION_KINDS
};

typedef struct {
    uint8_t kind; /* enum MissionKind */
    uint8_t arg;
} Mission;

/* One mission for each of the n players, from the server's own dice. */
void mission_deal(Rng *rng, const Map *m, int n, Mission out[MAX_P]);
/* Is this mission (kind and arg in range for this map and player count) well formed? */
bool mission_valid(const Map *m, int n, int player, const Mission *ms);
/* Did `player` complete `ms` in the final world `w`? */
bool mission_done(const World *w, const Map *m, int n, int player, const Mission *ms);
/* The mission in a line of Chinese, e.g. "結束時佔有 c3". */
void mission_text(const Map *m, const Mission *ms, char *out, size_t cap);
/* Territories (neutral and HQ) player k owns in w. */
int mission_owned(const World *w, const Map *m, int k);

#endif
