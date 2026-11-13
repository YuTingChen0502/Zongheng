/* engine.c - rules engine. Steps follow R7.2 exactly; each TODO names its rule. */
#include "engine.h"

#include <string.h>

static void emit(Events *out, uint8_t type, int region, int a, int b, int32_t value)
{
    if (out->n >= MAX_EVENTS)
        return;
    Event *e = &out->ev[out->n++];
    e->type = type;
    e->region = (int8_t)region;
    e->a = (int8_t)a;
    e->b = (int8_t)b;
    e->value = value;
}

void engine_init(World *w, const Map *m, const Params *p, uint64_t seed)
{
    memset(w, 0, sizeof *w); /* also zeroes padding, keeping memcmp meaningful */
    rng_seed(&w->rng, seed);
    for (int r = 0; r < MAX_R; r++) {
        w->region[r].owner = NO_PLAYER;
        w->region[r].timer_side = NO_PLAYER;
        w->region[r].standoff_since = -1;
    }
    for (int k = 0; k < p->players; k++) {
        int hq = m->hq[k];
        w->region[hq].owner = (int8_t)k;               /* R1.2 */
        w->region[hq].units[k] = (uint16_t)p->start_units;
    }
    w->next_object_tick = p->object_interval;
}

static bool valid_player(const Params *p, int k) { return k >= 0 && k < p->players; }
static bool valid_region(const Map *m, int r) { return r >= 0 && r < m->n; }

static bool has_march(const World *w, int player, uint16_t depart_id)
{
    for (int i = 0; i < MAX_MARCH; i++)
        if (w->march[i].used && w->march[i].player == player && w->march[i].depart_id == depart_id)
            return true;
    return false;
}

bool engine_cmd_valid(const World *w, const Map *m, const Params *p, int player, const Cmd *c)
{
    if (!valid_player(p, player) || w->offline[player])
        return false;
    switch (c->op) {
    case CMD_DEPART:
        return valid_region(m, c->u.depart.from) && c->u.depart.count >= 1 &&
               c->u.depart.count <= w->region[c->u.depart.from].units[player] &&
               !has_march(w, player, c->u.depart.depart_id);
    case CMD_REVEAL:
        /* Only "does this march exist". A wrong destination is not invalid: it is a
         * failed reveal, which the rules handle by sending the march home (R3.5). */
        return has_march(w, player, c->u.reveal.depart_id);
    case CMD_JOIN:
        return valid_player(p, c->u.join.leader) && c->u.join.leader != player &&
               valid_region(m, c->u.join.region);
    case CMD_ALLOW:
        return valid_player(p, c->u.allow.player) && c->u.allow.player != player;
    case CMD_DEFECT:
        return true; /* defecting while not in an alliance is a harmless no-op for the rules */
    case CMD_FIRE:
        return valid_region(m, c->u.fire.region) && w->region[c->u.fire.region].units[player] > 0;
    case CMD_LINE:
        return valid_player(p, c->u.line.peer) && c->u.line.peer != player;
    case CMD_CARD:
        return w->hand_count[player] > 0;
    default:
        return false;
    }
}

/* Drop every command that cannot apply, judged on the world at the start of the tick.
 * Every client drops the same ones, so a buggy or hostile peer cannot split the game. */
static void filter_input(const World *w, const Map *m, const Params *p, const TickInput *in,
                         TickInput *ok, Events *out)
{
    memset(ok, 0, sizeof *ok);
    for (int k = 0; k < p->players && k < MAX_P; k++) {
        ok->went_offline[k] = in->went_offline[k];
        if (w->offline[k])
            continue; /* R7.4: an offline player's commands count as empty, not invalid */
        int n = in->ncmd[k] < MAX_CMDS ? in->ncmd[k] : MAX_CMDS;
        for (int i = 0; i < n; i++) {
            const Cmd *c = &in->cmd[k][i];
            if (engine_cmd_valid(w, m, p, k, c))
                ok->cmd[k][ok->ncmd[k]++] = *c;
            else
                emit(out, EV_INVALID_CMD, -1, k, NO_PLAYER, c->op);
        }
    }
}

static bool in_endgame(const World *w, const Params *p)
{
    return w->tick >= p->match_ticks - p->endgame_ticks; /* R1.3 */
}

/* R7.2 step 1 */
static void step_commands(World *w, const Map *m, const Params *p, const TickInput *in, Events *out)
{
    (void)w; (void)m; (void)p; (void)in; (void)out;
    /* TODO order: allow list (R4.1) -> defect (R4.7) -> same-region join (R4.2)
     *   -> secret line (R6.4) -> card (R6.6) -> depart (R3.2, R3.5) */
}

/* R7.2 step 2 */
static void step_arrivals(World *w, const Map *m, const Params *p, Events *out)
{
    (void)w; (void)m; (void)p; (void)out;
    /* TODO reveal + verify commit, merge, join, defect takes effect, failed reveal returns (R3.5, R3.6) */
}

/* R7.2 step 3 */
static void step_fights(World *w, const Map *m, const Params *p, Events *out)
{
    (void)w; (void)m; (void)p; (void)out;
    /* TODO attack arrivals, ordered fire, standoff timeout (R5.1-R5.5) */
}

/* R7.2 step 4 */
static void step_timers_and_score(World *w, const Map *m, const Params *p, Events *out)
{
    (void)out;
    /* TODO capture (R2.2), objects (R2.6, R2.7), refill (R2.9) */

    /* R2.4 territory points, paid once per second (every TICKS_PER_SEC ticks) */
    if ((w->tick + 1) % TICKS_PER_SEC == 0) {
        int mult = in_endgame(w, p) ? p->endgame_mult : 1;
        for (int r = 0; r < m->n; r++) {
            int o = w->region[r].owner;
            if (o != NO_PLAYER && m->type[r] != REGION_GENERAL)
                w->score[o] += (int64_t)p->territory_centi * mult;
        }
    }
}

/* R7.2 step 5 */
static void step_spawn(World *w, const Map *m, const Params *p, Events *out)
{
    (void)w; (void)m; (void)p; (void)out;
    /* TODO R2.5 object spawn via w->rng; interval halves in endgame (R1.3) */
}

void engine_step(World *w, const Map *m, const Params *p, const TickInput *in, Events *out)
{
    out->n = 0;
    for (int k = 0; k < p->players; k++)
        if (in->went_offline[k])
            w->offline[k] = true; /* R7.4: offline players' commands are ignored */

    if (w->tick == p->match_ticks - p->endgame_ticks)
        emit(out, EV_ENDGAME, -1, NO_PLAYER, NO_PLAYER, 0);

    TickInput ok;
    filter_input(w, m, p, in, &ok, out);
    step_commands(w, m, p, &ok, out);
    step_arrivals(w, m, p, out);
    step_fights(w, m, p, out);
    step_timers_and_score(w, m, p, out);
    step_spawn(w, m, p, out);
    w->tick++;
}

/* FNV-1a over public fields in a fixed order, field by field (never whole structs, so
 * padding never leaks in). Excludes private data (march destinations before reveal,
 * commits, card kinds) so every client can compute it. Covered: tick, every region,
 * active marches, alliances, scores, hand counts, offline flags, object timer, RNG. */
static void fnv(uint64_t *h, const void *data, size_t n)
{
    const uint8_t *b = data;
    for (size_t i = 0; i < n; i++) {
        *h ^= b[i];
        *h *= 0x100000001B3ULL;
    }
}

uint64_t world_fingerprint(const World *w)
{
    uint64_t h = 0xCBF29CE484222325ULL;
    fnv(&h, &w->tick, sizeof w->tick);
    for (int r = 0; r < MAX_R; r++) {
        const Region *g = &w->region[r];
        fnv(&h, &g->owner, sizeof g->owner);
        fnv(&h, g->units, sizeof g->units);
        fnv(&h, &g->object, sizeof g->object);
        fnv(&h, &g->timer_side, sizeof g->timer_side);
        fnv(&h, &g->timer_ticks, sizeof g->timer_ticks);
        fnv(&h, &g->standoff_since, sizeof g->standoff_since);
    }
    for (int i = 0; i < MAX_MARCH; i++) {
        const March *mv = &w->march[i];
        if (!mv->used)
            continue;
        fnv(&h, &mv->depart_id, sizeof mv->depart_id);
        fnv(&h, &mv->player, sizeof mv->player);
        fnv(&h, &mv->from, sizeof mv->from);
        fnv(&h, &mv->count, sizeof mv->count);
        fnv(&h, &mv->arrive_tick, sizeof mv->arrive_tick);
        fnv(&h, &mv->defected, sizeof mv->defected);
    }
    /* Alliances are public (R6.2) and drive every later fight; hashing them catches a
     * split the tick it happens instead of when unit counts finally differ. */
    for (int i = 0; i < MAX_P; i++) {
        const Alliance *al = &w->alliance[i];
        if (!al->used)
            continue;
        fnv(&h, &i, sizeof i);
        fnv(&h, &al->region, sizeof al->region);
        fnv(&h, &al->leader, sizeof al->leader);
        fnv(&h, &al->nmembers, sizeof al->nmembers);
        fnv(&h, al->members, al->nmembers);
        fnv(&h, &al->allow, sizeof al->allow);
    }
    fnv(&h, w->score, sizeof w->score);
    fnv(&h, w->hand_count, sizeof w->hand_count);
    fnv(&h, w->offline, sizeof w->offline);
    fnv(&h, &w->next_object_tick, sizeof w->next_object_tick);
    /* The shared RNG state: any divergence that touched randomness shows up here
     * (OpenTTD uses its RNG state as the whole desync checksum). */
    fnv(&h, &w->rng.s, sizeof w->rng.s);
    return h;
}

void make_view(const World *w, const Map *m, int player, View *out)
{
    memset(out, 0, sizeof *out);
    out->world = w;
    out->player = player;

    /* R6.1: regions with your units, plus their neighbours. Marching units give no vision (R3.3). */
    for (int r = 0; r < m->n; r++) {
        if (w->region[r].units[player] == 0)
            continue;
        out->visible[r] = true;
        for (int i = 0; i < m->nadj[r]; i++)
            out->visible[m->adj[r][i]] = true;
    }

    /* 被盯上 (glossary): every player tied for the top score */
    int64_t best = w->score[0];
    for (int k = 1; k < m->players; k++)
        if (w->score[k] > best)
            best = w->score[k];
    for (int k = 0; k < m->players; k++)
        out->spotlit[k] = w->score[k] == best;
}
