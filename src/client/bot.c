/* bot.c - the computer player: decide() picks commands from the world (5.12) */
#include "client.h"

/* ---------- bot ---------- */


/* Are a and b in the same alliance anywhere? Allies are not targets. */
static bool allied(int a, int b)
{
    for (int i = 0; i < MAX_P; i++) {
        const Alliance *al = &G.world.alliance[i];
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

/* Strongest side in r other than mine, and its size (0 if none). */
int strongest_other(int r, int me, int *size)
{
    int count[MAX_P] = {0}, best = NO_PLAYER;
    int mine = engine_side_of(&G.world, r, me);
    for (int k = 0; k < G.n; k++) {
        int u = G.world.region[r].units[k];
        int s = engine_side_of(&G.world, r, k);
        if (u && s != mine && !allied(k, me))
            count[s] += u;
    }
    *size = 0;
    for (int s = 0; s < G.n; s++)
        if (count[s] > *size) {
            *size = count[s];
            best = s;
        }
    return best;
}

/* Is region r worth walking to for player me standing with `strength` units? */
static bool bot_goal(int r, int me, int strength)
{
    const Region *g = &G.world.region[r];
    int enemy;
    strongest_other(r, me, &enemy);
    if (enemy)
        return enemy < strength;         /* only pick fights we win */
    if (g->object)
        return true;                     /* 人手 / 檔案 */
    return G.map.type[r] != REGION_GENERAL && g->owner != me && !(g->owner >= 0 && allied(g->owner, me));
}

/* First step from `from` toward the nearest goal (BFS over the map), or -1. */
static int bot_next_step(int from, int strength)
{
    int prev[MAX_R], queue[MAX_R], head = 0, tail = 0;
    for (int r = 0; r < G.map.n; r++)
        prev[r] = -2;
    prev[from] = -1;
    queue[tail++] = from;
    while (head < tail) {
        int r = queue[head++];
        if (r != from && bot_goal(r, G.me, strength)) {
            while (prev[r] != from)
                r = prev[r];
            return r;
        }
        for (int i = 0; i < G.map.nadj[r]; i++) {
            int nb = G.map.adj[r][i];
            if (prev[nb] == -2) {
                prev[nb] = r;
                queue[tail++] = nb;
            }
        }
    }
    return -1;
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

/* A deliberately simple strategy (P0): every 2 seconds each stack walks toward the nearest
 * object, unowned territory, or weaker enemy. Bots let anyone join them; a bot facing a
 * stronger side asks to join it instead of dying, and in the endgame it may defect
 * (R1.3 pushes alliances apart). It reads the full world (no fog) for now.
 * Runs on the tick thread, the only writer of G.world, so reading without the lock is safe. */
void bot_think(void)
{
    if (G.cur_tick == 0) { /* open doors: allow everyone (R4.1) */
        pthread_mutex_lock(&G.mx);
        for (int k = 0; k < G.n; k++)
            if (k != G.me) {
                Cmd c;
                memset(&c, 0, sizeof c);
                c.op = CMD_ALLOW;
                c.u.allow.add = 1;
                c.u.allow.player = (uint8_t)k;
                queue_cmd(&c);
            }
        pthread_mutex_unlock(&G.mx);
        return;
    }
    if ((G.cur_tick + G.me) % (2 * TICKS_PER_SEC) != 0)
        return;

    if (G.nhand > 0) { /* use cards as they come: watch the leader's HQ, tap whoever is talking */
        pthread_mutex_lock(&G.mx);
        int kind = G.hand[0], a = -1, b = -1;
        if (kind == CARD_WATCH) {
            int best = 0; /* the biggest stack that is not ours: where the next march will come from */
            a = G.map.hq[G.me];
            for (int r = 0; r < G.map.n; r++) {
                int units = 0;
                for (int k = 0; k < G.n; k++)
                    if (k != G.me && !allied(k, G.me))
                        units += G.world.region[r].units[k];
                if (units > best) {
                    best = units;
                    a = r;
                }
            }
        } else {
            for (int k = 0; k < G.n && a < 0; k++)
                if (k != G.me && G.world.line[k] > k && G.world.line[k] != G.me) {
                    a = k;
                    b = G.world.line[k];
                }
            if (a < 0) {
                a = (int)rng_below(&G.local_rng, (uint32_t)G.n);
                b = (a + 1 + (int)rng_below(&G.local_rng, (uint32_t)G.n - 1)) % G.n;
            }
        }
        queue_card(kind, a, b < 0 ? 0 : b);
        pthread_mutex_unlock(&G.mx);
    }

    if (G.world.line[G.me] < 0 && rng_below(&G.local_rng, 6) == 0) { /* small talk on secret lines (R6.4) */
        int k = (int)rng_below(&G.local_rng, (uint32_t)G.n);
        if (k != G.me)
            ui_call(k);
    } else if (G.world.line[G.me] >= 0 && rng_below(&G.local_rng, 2) == 0) {
        char text[32], rn[8];
        region_name((int)rng_below(&G.local_rng, (uint32_t)G.map.n), rn);
        snprintf(text, sizeof text, "我要去 %s", rn);
        ui_send_line(text);
    }

    bool endgame = G.world.tick >= G.params.match_ticks - G.params.endgame_ticks;
    bool in_alliance = false;
    for (int r = 0; r < G.map.n; r++)
        in_alliance |= G.world.region[r].units[G.me] && engine_alliance_at(&G.world, r, G.me) >= 0;
    if (in_alliance && endgame && rng_below(&G.local_rng, 4) == 0) {
        pthread_mutex_lock(&G.mx);
        Cmd c;
        memset(&c, 0, sizeof c);
        c.op = CMD_DEFECT; /* 倒戈 */
        queue_cmd(&c);
        pthread_mutex_unlock(&G.mx);
        return;
    }

    for (int r = 0; r < G.map.n; r++) {
        int units = G.world.region[r].units[G.me];
        if (!units)
            continue;
        const Region *g = &G.world.region[r];
        int a = engine_alliance_at(&G.world, r, G.me);
        if (a >= 0 && G.world.alliance[a].leader != G.me)
            continue;                    /* members follow their leader (R4.4) */
        int big, other = strongest_other(r, G.me, &big);
        int mine = 0;
        for (int k = 0; k < G.n; k++)
            if (G.world.region[r].units[k] && engine_side_of(&G.world, r, k) == engine_side_of(&G.world, r, G.me))
                mine += G.world.region[r].units[k];
        pthread_mutex_lock(&G.mx);
        if (other >= 0 && a < 0 && big >= mine && ((G.world.allow[other] >> G.me) & 1)) {
            queue_join(other, r);        /* standing off against a stronger side: join it */
            pthread_mutex_unlock(&G.mx);
            continue;
        }
        if (other >= 0 && big < mine && g->standoff_since >= 0) {
            Cmd c;
            memset(&c, 0, sizeof c);
            c.op = CMD_FIRE;
            c.u.fire.region = (uint8_t)r;
            queue_cmd(&c);
            pthread_mutex_unlock(&G.mx);
            continue;
        }
        pthread_mutex_unlock(&G.mx);
        if (g->timer_side == engine_side_of(&G.world, r, G.me))
            continue;                    /* busy capturing or picking up here */
        int keep = r == G.map.hq[G.me] && units > 1 ? 1 : 0;
        if (a < 0 && units - keep > 0) { /* a stronger neighbour that lets us in: walk over and join it (R4.2) */
            int join_at = -1, join_side = NO_PLAYER;
            for (int i = 0; i < G.map.nadj[r] && join_at < 0; i++) {
                int nb = G.map.adj[r][i], their, side = strongest_other(nb, G.me, &their);
                if (side >= 0 && their > mine && ((G.world.allow[side] >> G.me) & 1)) {
                    join_at = nb;
                    join_side = side;
                }
            }
            if (join_at >= 0 && rng_below(&G.local_rng, 2) == 0) {
                pthread_mutex_lock(&G.mx);
                queue_join(join_side, join_at);
                queue_move(r, units - keep, join_at);
                pthread_mutex_unlock(&G.mx);
                continue;
            }
        }
        int step = bot_next_step(r, mine - keep);
        if (step < 0)
            continue;
        pthread_mutex_lock(&G.mx);
        queue_move(r, units - keep, step);
        pthread_mutex_unlock(&G.mx);
    }
}
