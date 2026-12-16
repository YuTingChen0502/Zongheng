/* bot_brain.h - the computer player's decisions (design doc 5.12: decide()), free of any network
 *
 * bot_decide() reads the world and asks for actions through a BotIO; it never touches sockets,
 * locks or clocks. The client (src/client/bot.c) plugs it into the lockstep command queue; the
 * balance simulator (tools/sim.c) plugs it straight into engine_step. An LLM player replaces
 * this function and keeps the same BotIO.
 */
#ifndef ZH_BOT_BRAIN_H
#define ZH_BOT_BRAIN_H

#include <stdbool.h>

#include "engine.h"

typedef struct {
    void *ctx;
    void (*cmd)(void *ctx, const Cmd *c);                         /* allow, defect, join, fire, line */
    bool (*move)(void *ctx, int from, int count, int dest);        /* depart with a secret destination */
    void (*card)(void *ctx, int kind, int a, int b);               /* use a card we hold (may be NULL) */
    void (*say)(void *ctx, const char *text);                      /* text on our secret line (may be NULL) */
} BotIO;

typedef struct {
    const World *w;
    const Map *m;
    const Params *p;
    int n, me;
    const uint8_t *hand;  /* card kinds we hold, oldest first */
    int nhand;
    Rng *rng;             /* private randomness (never World.rng) */
} BotView;

/* Called once per tick, before the tick's commands go out. */
void bot_decide(const BotView *v, const BotIO *io);

/* Strongest side in r other than me (and my allies), and its size (0 if none). */
int bot_strongest_other(const World *w, int n, int r, int me, int *size);
/* Are a and b in the same alliance anywhere? */
bool bot_allied(const World *w, int a, int b);
/* "a3": column letter and row number, as the interfaces show regions. */
void bot_region_name(const Map *m, int r, char out[REGION_NAME_LEN]);

#endif
