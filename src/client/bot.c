/* bot.c - the computer player inside the client: bot_decide() (src/core/bot_brain.c) wired to the
 * lockstep command queue (5.12). The LLM player (llm.c) takes over while its calls work. */
#include "client.h"

#include "bot_brain.h"

int strongest_other(int r, int me, int *size)
{
    return bot_strongest_other(&G.world, G.n, r, me, size);
}

void queue_cmd(const Cmd *c) /* caller holds G.mx */
{
    if (G.nqueue < MAX_CMDS - 4)
        G.queue[G.nqueue++] = *c;
}

void queue_join(int leader, int region) /* caller holds G.mx */
{
    Cmd c;
    memset(&c, 0, sizeof c);
    c.op = CMD_JOIN;
    c.u.join.leader = (uint8_t)leader;
    c.u.join.region = (uint8_t)region;
    queue_cmd(&c);
}

static void io_cmd(void *ctx, const Cmd *c)
{
    (void)ctx;
    pthread_mutex_lock(&G.mx);
    queue_cmd(c);
    pthread_mutex_unlock(&G.mx);
}

static bool io_move(void *ctx, int from, int count, int dest)
{
    (void)ctx;
    pthread_mutex_lock(&G.mx);
    bool ok = queue_move(from, count, dest);
    pthread_mutex_unlock(&G.mx);
    return ok;
}

static void io_card(void *ctx, int kind, int a, int b)
{
    (void)ctx;
    pthread_mutex_lock(&G.mx);
    queue_card(kind, a, b);
    pthread_mutex_unlock(&G.mx);
}

static void io_say(void *ctx, const char *text)
{
    (void)ctx;
    ui_send_line(text); /* takes G.mx itself */
}

/* Runs on the tick thread, the only writer of G.world, so reading the world without the lock is safe. */
void bot_think(void)
{
    pthread_mutex_lock(&G.mx);
    uint8_t hand[8];
    int nhand = G.nhand;
    memcpy(hand, G.hand, sizeof hand);
    pthread_mutex_unlock(&G.mx);
    BotView v = {&G.world, &G.map, &G.params, G.n, G.me, hand, nhand, &G.local_rng};
    BotIO io = {NULL, io_cmd, io_move, io_card, io_say};
    bot_decide(&v, &io);
}
