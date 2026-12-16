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

void bot_region_name(const Map *m, int r, char out[REGION_NAME_LEN])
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

/* Strongest visible enemy side in r (full info if visible, otherwise only spotlit players per R6.2). */
static int visible_strongest_other(const World *w, const View *view, int n, int r, int me, int *size)
{
    int count[MAX_P] = {0}, best = NO_PLAYER;
    int mine = engine_side_of(w, r, me);
    bool vis = view->visible[r];
    for (int k = 0; k < n; k++) {
        if (!vis && !view->spotlit[k])
            continue;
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

/* Effective strength needed to beat a defender: HQ (hq_defense_pct) or pass (pass_defense_pct) bonus. */
static int effective_def(const BotView *v, int r, int enemy)
{
    const Map *m = v->m;
    const Region *g = &v->w->region[r];
    int pct = v->p->hq_defense_pct > 100 ? v->p->hq_defense_pct : 100;
    if (enemy > 0 && pct > 100 && m->type[r] == REGION_HQ && m->hq_of[r] >= 0 && g->owner == m->hq_of[r])
        return (enemy * pct + 99) / 100;
    int pp = v->p->pass_defense_pct > 100 ? v->p->pass_defense_pct : 100;
    if (m->kind[r] == KIND_PASS && pp > 100)
        return (enemy * pp + 99) / 100; /* R2.11: the holder of a pass fights stronger */
    return enemy;
}

/* Is region r worth walking to for me standing with `strength` units? Obeys fog of war (R6.1/R6.2). */
static bool goal(const BotView *v, const View *view, int r, int strength)
{
    const Region *g = &v->w->region[r];
    if (closed(v, r))
        return false;
    bool friendly_owner = g->owner == v->me || (g->owner >= 0 && bot_allied(v->w, g->owner, v->me));
    int enemy = 0;
    visible_strongest_other(v->w, view, v->n, r, v->me, &enemy);
    if (view->visible[r]) {
        int def = effective_def(v, r, enemy) + effective_def(v, r, g->neutral_units);
        if (def > 0)
            return def < strength;         /* only pick fights we win */
        return !friendly_owner;
    }
    /* Fogged region: only ownership and spotlit units are public (R6.2).
     * Never peek at hidden garrisons; assume unspotted regions still hold a garrison. */
    if (friendly_owner && enemy == 0)
        return false;
    int est = enemy > 0 ? effective_def(v, r, enemy)
            : g->owner == NO_PLAYER ? effective_def(v, r, (v->m->kind[r] == KIND_CITY ? v->p->city_garrison : v->p->neutral_units) + v->m->bonus[r])
            : effective_def(v, r, v->p->start_units);
    return est < strength;
}

/* First step from `from` toward the nearest goal (BFS over the map), or -1. */
static int next_step(const BotView *v, const View *view, int from, int strength)
{
    int prev[MAX_R], queue[MAX_R], head = 0, tail = 0;
    for (int r = 0; r < v->m->n; r++)
        prev[r] = -2;
    prev[from] = -1;
    queue[tail++] = from;
    while (head < tail) {
        int r = queue[head++];
        if (r != from && goal(v, view, r, strength)) {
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
 * unowned territory or weaker enemy using only its fog-of-war View (R6.1/R6.2). Bots let anyone join them; a bot
 * facing a stronger side asks to join it instead of dying, and in the endgame it may defect (R1.3). */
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
    /* R4.8: answer requests to join us at once; one who just defected stays out */
    for (int k = 0; k < n; k++)
        if (k != me && engine_asking(w, k, me) && w->tick >= w->exposed_until[k])
            simple(io, CMD_ALLOW, 1, k);
    if (rng_below(v->rng, 2 * TICKS_PER_SEC) != 0)
        return;

    View view;
    make_view(w, m, me, &view);

    if (v->nhand > 0 && io->card) { /* watch a fogged enemy castle (no peeking), or tap an active secret line */
        int kind = v->hand[0], a = -1, b = -1;
        if (kind == CARD_WATCH) {
            int cand[MAX_R], nc = 0;
            for (int r = 0; r < m->n; r++) {
                int o = w->region[r].owner;
                if (!view.visible[r] && o >= 0 && o != me && !bot_allied(w, o, me))
                    cand[nc++] = r;
            }
            if (nc == 0) {
                for (int r = 0; r < m->n; r++)
                    if (!view.visible[r])
                        cand[nc++] = r;
            }
            a = nc > 0 ? cand[rng_below(v->rng, (uint32_t)nc)] : m->hq[me];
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
        char text[32], rn[REGION_NAME_LEN];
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
        /* Like a person: out of a castle we own, usually send half (派兵：一半), so it is not left empty for
         * anyone to walk into. Everyone goes only when it counts: the next castle falls to all of us but
         * not to half, and no enemy stands next door to take the castle we leave empty.
         * The HQ always keeps one. */
        int keep_all = r == m->hq[me] && units > 1 ? 1 : 0;
        int keep = keep_all;
        if (w->region[r].owner == me && units - units / 2 > keep)
            keep = units - units / 2;
        bool threat = false; /* enemy units next door: leaving this castle empty would hand it over */
        for (int i = 0; i < m->nadj[r] && !threat; i++) {
            int nb = m->adj[r][i], their = 0;
            threat = view.visible[nb] && visible_strongest_other(w, &view, n, nb, me, &their) >= 0 && their > 0;
        }
        if (keep > keep_all && !threat && next_step(v, &view, r, mine - keep) < 0) {
            int all = next_step(v, &view, r, mine - keep_all);
            if (all >= 0 && goal(v, &view, all, mine - keep_all))
                keep = keep_all; /* 全軍撲擊: a castle next door falls to all of us */
        }
        if (units - keep <= 0)
            continue;
        if (a < 0 && units - keep > 0) { /* a stronger neighbour that lets us in: walk over and join it (R4.2) */
            int join_at = -1, join_side = NO_PLAYER, ask_at = -1, ask_side = NO_PLAYER;
            for (int i = 0; i < m->nadj[r] && join_at < 0; i++) {
                int nb = m->adj[r][i], their, side = bot_strongest_other(w, n, nb, me, &their);
                if (side >= 0 && their > mine && ((w->allow[side] >> me) & 1)) {
                    join_at = nb;
                    join_side = side;
                } else if (side >= 0 && their > mine && ask_at < 0) {
                    ask_at = nb;
                    ask_side = side;
                }
            }
            /* R4.8: a stronger neighbour that has not let us in yet: ask first, walk over once allowed */
            if (join_at < 0 && ask_at >= 0 && w->ask_until[me] <= w->tick && rng_below(v->rng, 4) == 0)
                simple(io, CMD_JOIN, ask_side, ask_at);
            if (join_at >= 0 && rng_below(v->rng, 2) == 0) {
                simple(io, CMD_JOIN, join_side, join_at);
                io->move(io->ctx, r, units - keep, join_at);
                continue;
            }
        }
        int step = next_step(v, &view, r, mine - keep);
        if (step < 0)
            continue;
        io->move(io->ctx, r, units - keep, step);
    }
}
