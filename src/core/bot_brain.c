/* bot_brain.c - the computer player's decisions; see bot_brain.h */
#include "bot_brain.h"

#include <stdio.h>
#include <string.h>

bool bot_allied(const World *w, int a, int b)
{
    for (int i = 0; i < MAX_P; i++) {
        const Alliance *al = &w->alliance[i];
        if (!al->used)
            continue;
        bool has_a = al->leader == a, has_b = al->leader == b;
        for (int j = 0; j < al->nmembers; j++) {
            has_a |= al->members[j] == a;
            has_b |= al->members[j] == b;
        }
        if (has_a && has_b)
            return true;
    }
    return false;
}

int bot_strongest_other(const World *w, int n, int r, int me, int *size)
{
    int count[MAX_P] = {0}, best = NO_PLAYER;
    int mine = engine_side_of(w, r, me);
    for (int k = 0; k < n; k++) {
        int u = w->region[r].units[k];
        int s = engine_side_of(w, r, k);
        if (u && s != mine && !bot_allied(w, k, me))
            count[s] += u;
    }
    *size = 0;
    for (int s = 0; s < n; s++)
        if (count[s] > *size) {
            *size = count[s];
            best = s;
        }
    return best;
}

void bot_region_name(const Map *m, int r, char out[8])
{
    map_region_name(m, r, out);
}

/* Would a march leaving now be turned back from r, someone else's protected HQ (R2.10)? */
static bool closed(const BotView *v, int r)
{
    const Map *m = v->m;
    return m->type[r] == REGION_HQ && m->hq_of[r] >= 0 && m->hq_of[r] != v->me &&
           v->w->region[r].owner == m->hq_of[r] &&
           v->w->tick + v->p->cmd_delay + v->p->march_ticks < v->p->hq_protect_ticks;
}

/* Is region r worth walking to for me standing with `strength` units? */
static bool goal(const BotView *v, int r, int strength)
{
    const Region *g = &v->w->region[r];
    if (closed(v, r))
        return false;
    int enemy;
    bot_strongest_other(v->w, v->n, r, v->me, &enemy);
    int def = enemy + g->neutral_units;
    if (def > 0)
        return def < strength;         /* only pick fights we win */
    return g->owner != v->me && !(g->owner >= 0 && bot_allied(v->w, g->owner, v->me));
}

/* First step from `from` toward the nearest goal (BFS over the map), or -1. */
static int next_step(const BotView *v, int from, int strength)
{
    int prev[MAX_R], queue[MAX_R], head = 0, tail = 0;
    for (int r = 0; r < v->m->n; r++)
        prev[r] = -2;
    prev[from] = -1;
    queue[tail++] = from;
    while (head < tail) {
        int r = queue[head++];
        if (r != from && goal(v, r, strength)) {
            while (prev[r] != from)
                r = prev[r];
            return r;
        }
        int na = v->m->nadj[r], order[MAX_ADJ];
        for (int i = 0; i < na; i++) /* random neighbour order: no favourite direction, so no seat is favoured */
            order[i] = v->m->adj[r][i];
        for (int i = na - 1; i > 0; i--) {
            int j = (int)rng_below(v->rng, (uint32_t)i + 1), x = order[i];
            order[i] = order[j];
            order[j] = x;
        }
        for (int i = 0; i < na; i++) {
            int nb = order[i];
            if (prev[nb] == -2 && !closed(v, nb)) {
                prev[nb] = r;
                queue[tail++] = nb;
            }
        }
    }
    return -1;
}

static void simple(const BotIO *io, uint8_t op, int a, int b)
{
    Cmd c;
    memset(&c, 0, sizeof c);
    c.op = op;
    if (op == CMD_ALLOW) {
        c.u.allow.add = (uint8_t)a;
        c.u.allow.player = (uint8_t)b;
    } else if (op == CMD_JOIN) {
        c.u.join.leader = (uint8_t)a;
        c.u.join.region = (uint8_t)b;
    } else if (op == CMD_LINE) {
        c.u.line.open = (uint8_t)a;
        c.u.line.peer = (uint8_t)b;
    }
    io->cmd(io->ctx, &c);
}

/* A deliberately simple strategy (P0): about every 2 seconds (at a random tick) each stack walks toward the nearest
 * object, unowned territory, or weaker enemy. Bots let anyone join them; a bot facing a
 * stronger side asks to join it instead of dying, and in the endgame it may defect
 * (R1.3 pushes alliances apart). It reads the full world (no fog) for now. */
void bot_decide(const BotView *v, const BotIO *io)
{
    const World *w = v->w;
    const Map *m = v->m;
    int me = v->me, n = v->n;
    if (w->eliminated[me])
        return;
    if (w->tick == 0) { /* open doors: allow everyone (R4.1) */
        for (int k = 0; k < n; k++)
            if (k != me)
                simple(io, CMD_ALLOW, 1, k);
        return;
    }
    /* About once every 2 seconds, at a random tick. A fixed stagger ((tick + me) % 8) let the bot
     * that always moved last in each round react to everyone else's departures, and with instant
     * captures that compounded: player B won 57% of 6-player zh-sim matches (docs/balance.md). */
    if (rng_below(v->rng, 2 * TICKS_PER_SEC) != 0)
        return;

    if (v->nhand > 0 && io->card) { /* use cards as they come: watch the biggest foreign stack, tap whoever is talking */
        int kind = v->hand[0], a = -1, b = -1;
        if (kind == CARD_WATCH) {
            int best = 0;
            a = m->hq[me];
            for (int r = 0; r < m->n; r++) {
                int units = 0;
                for (int k = 0; k < n; k++)
                    if (k != me && !bot_allied(w, k, me))
                        units += w->region[r].units[k];
                if (units > best) {
                    best = units;
                    a = r;
                }
            }
        } else {
            for (int k = 0; k < n && a < 0; k++)
                if (k != me && w->line[k] > k && w->line[k] != me) {
                    a = k;
                    b = w->line[k];
                }
            if (a < 0) {
                a = (int)rng_below(v->rng, (uint32_t)n);
                b = (a + 1 + (int)rng_below(v->rng, (uint32_t)n - 1)) % n;
            }
        }
        io->card(io->ctx, kind, a, b < 0 ? 0 : b);
    }

    if (w->line[me] < 0 && rng_below(v->rng, 6) == 0) { /* small talk on secret lines (R6.4) */
        int k = (int)rng_below(v->rng, (uint32_t)n);
        if (k != me)
            simple(io, CMD_LINE, 1, k);
    } else if (w->line[me] >= 0 && rng_below(v->rng, 2) == 0 && io->say) {
        char text[32], rn[8];
        bot_region_name(m, (int)rng_below(v->rng, (uint32_t)m->n), rn);
        snprintf(text, sizeof text, "我要去 %s", rn);
        io->say(io->ctx, text);
    }

    bool endgame = w->tick >= v->p->match_ticks - v->p->endgame_ticks;
    bool in_alliance = false;
    for (int r = 0; r < m->n; r++)
        in_alliance |= w->region[r].units[me] && engine_alliance_at(w, r, me) >= 0;
    if (in_alliance && endgame && rng_below(v->rng, 4) == 0) {
        simple(io, CMD_DEFECT, 0, 0); /* 倒戈 */
        return;
    }

    for (int r = 0; r < m->n; r++) {
        int units = w->region[r].units[me];
        if (!units)
            continue;
        int a = engine_alliance_at(w, r, me);
        if (a >= 0 && w->alliance[a].leader != me)
            continue;                    /* members follow their leader (R4.4) */
        int mine = 0;
        for (int k = 0; k < n; k++)
            if (w->region[r].units[k] && engine_side_of(w, r, k) == engine_side_of(w, r, me))
                mine += w->region[r].units[k];
        int keep = r == m->hq[me] && units > 1 ? 1 : 0;
        if (a < 0 && units - keep > 0) { /* a stronger neighbour that lets us in: walk over and join it (R4.2) */
            int join_at = -1, join_side = NO_PLAYER;
            for (int i = 0; i < m->nadj[r] && join_at < 0; i++) {
                int nb = m->adj[r][i], their, side = bot_strongest_other(w, n, nb, me, &their);
                if (side >= 0 && their > mine && ((w->allow[side] >> me) & 1)) {
                    join_at = nb;
                    join_side = side;
                }
            }
            if (join_at >= 0 && rng_below(v->rng, 2) == 0) {
                simple(io, CMD_JOIN, join_side, join_at);
                io->move(io->ctx, r, units - keep, join_at);
                continue;
            }
        }
        int step = next_step(v, r, mine - keep);
        if (step < 0)
            continue;
        io->move(io->ctx, r, units - keep, step);
    }
}
