/* engine.c - rules engine. Steps follow R7.2 exactly; each TODO names its rule. */
#include "engine.h"

#include <string.h>

#include "sha256.h"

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

void engine_commit(uint8_t dest, const uint8_t nonce[NONCE_LEN], uint16_t depart_id, uint8_t out[COMMIT_LEN])
{
    uint8_t buf[1 + NONCE_LEN + 2];
    buf[0] = dest;
    memcpy(buf + 1, nonce, NONCE_LEN);
    buf[1 + NONCE_LEN] = (uint8_t)(depart_id >> 8);
    buf[2 + NONCE_LEN] = (uint8_t)depart_id;
    sha256(buf, sizeof buf, out);
}

int engine_total_units(const World *w, int player)
{
    int n = 0;
    for (int r = 0; r < MAX_R; r++)
        n += w->region[r].units[player];
    for (int i = 0; i < MAX_MARCH; i++)
        if (w->march[i].used && w->march[i].player == player)
            n += w->march[i].count;
    return n;
}

static int mult_now(const World *w, const Params *p) { return in_endgame(w, p) ? p->endgame_mult : 1; }

/* Number of sides with units in a region, and the only side if there is exactly one. */
static int sides_in(const Region *g, int players, int *only)
{
    int n = 0;
    *only = NO_PLAYER;
    for (int k = 0; k < players; k++)
        if (g->units[k] > 0) {
            n++;
            *only = k;
        }
    if (n != 1)
        *only = NO_PLAYER;
    return n;
}

static bool region_empty(const Region *g)
{
    for (int k = 0; k < MAX_P; k++)
        if (g->units[k])
            return false;
    return true;
}

/* Per-tick scratch passed between the R7.2 steps. */
typedef struct {
    bool fight[MAX_R];       /* fight this tick: attack arrival, ordered fire, standoff timeout */
    const TickInput *in;     /* for reveals, which are processed in step 2 */
} Scratch;

/* R7.2 step 1: allow list -> defect -> same-region join -> secret line -> card -> depart.
 * Alliances, lines and cards come with R4/R6; departures and fire orders are live. */
static void step_commands(World *w, const Map *m, const Params *p, Scratch *sc, Events *out)
{
    (void)m;
    const TickInput *in = sc->in;
    for (int k = 0; k < p->players; k++) { /* R7.3: lowest player id first */
        for (int i = 0; i < in->ncmd[k]; i++) {
            const Cmd *c = &in->cmd[k][i];
            if (c->op == CMD_FIRE) {
                /* R5.1: only meaningful in a standoff; otherwise nothing to fire at */
                Region *g = &w->region[c->u.fire.region];
                int only;
                if (sides_in(g, p->players, &only) >= 2)
                    sc->fight[c->u.fire.region] = true;
                continue;
            }
            if (c->op != CMD_DEPART)
                continue; /* TODO R4.1, R4.7, R4.2, R6.4, R6.6 */
            Region *g = &w->region[c->u.depart.from];
            if (c->u.depart.count > g->units[k]) {
                /* a second departure this tick took the units already */
                emit(out, EV_INVALID_CMD, c->u.depart.from, k, NO_PLAYER, c->op);
                continue;
            }
            int slot = -1;
            for (int j = 0; j < MAX_MARCH && slot < 0; j++)
                if (!w->march[j].used)
                    slot = j;
            if (slot < 0) {
                emit(out, EV_INVALID_CMD, c->u.depart.from, k, NO_PLAYER, c->op);
                continue;
            }
            March *mv = &w->march[slot];
            memset(mv, 0, sizeof *mv);
            mv->used = true;
            mv->depart_id = c->u.depart.depart_id;
            mv->player = (uint8_t)k;
            mv->from = c->u.depart.from;
            mv->count = c->u.depart.count;
            mv->arrive_tick = w->tick + p->march_ticks;
            mv->dest = -1;
            memcpy(mv->commit, c->u.depart.commit, COMMIT_LEN);
            g->units[k] = (uint16_t)(g->units[k] - c->u.depart.count); /* R3.2: leaves this tick */
            emit(out, EV_DEPART, mv->from, k, NO_PLAYER, mv->count);
        }
    }
}

static const Cmd *find_reveal(const TickInput *in, int player, uint16_t depart_id)
{
    for (int i = 0; i < in->ncmd[player]; i++) {
        const Cmd *c = &in->cmd[player][i];
        if (c->op == CMD_REVEAL && c->u.reveal.depart_id == depart_id)
            return c;
    }
    return NULL;
}

/* R7.2 step 2: reveal, then arrive per R3.6. Marches are handled in player order (R7.3),
 * then by slot, which is identical on every client. */
static void step_arrivals(World *w, const Map *m, const Params *p, Scratch *sc, Events *out)
{
    for (int k = 0; k < p->players; k++) {
        for (int i = 0; i < MAX_MARCH; i++) {
            March *mv = &w->march[i];
            if (!mv->used || mv->player != k || mv->arrive_tick != w->tick)
                continue;

            /* R3.5: verify the reveal against the commitment; on failure go back where we came from */
            int dest = mv->from;
            const Cmd *rv = find_reveal(sc->in, k, mv->depart_id);
            if (rv && map_adjacent(m, mv->from, rv->u.reveal.dest)) {
                uint8_t h[COMMIT_LEN];
                engine_commit(rv->u.reveal.dest, rv->u.reveal.nonce, mv->depart_id, h);
                if (memcmp(h, mv->commit, COMMIT_LEN) == 0)
                    dest = rv->u.reveal.dest;
            }
            if (dest == mv->from)
                emit(out, EV_REVEAL_FAIL, dest, k, NO_PLAYER, mv->count);

            /* R3.6 (without alliances): 1 own units -> merge; 3 empty -> occupy; 4 others -> attack */
            Region *g = &w->region[dest];
            bool own = g->units[k] > 0;
            bool empty = region_empty(g);
            g->units[k] = (uint16_t)(g->units[k] + mv->count);
            if (!own && !empty)
                sc->fight[dest] = true; /* 進攻抵達 */
            emit(out, EV_ARRIVE, dest, k, NO_PLAYER, mv->count);
            memset(mv, 0, sizeof *mv);
        }
    }
}

/* R5.3-R5.5: every side loses as many units as the second-largest side has. */
static void resolve_fight(World *w, const Params *p, int r, Events *out)
{
    Region *g = &w->region[r];
    int before[MAX_P], first = 0, second = 0;
    for (int k = 0; k < p->players; k++) {
        before[k] = g->units[k];
        if (before[k] > first) {
            second = first;
            first = before[k];
        } else if (before[k] > second) {
            second = before[k];
        }
    }
    int survivor = NO_PLAYER;
    for (int k = 0; k < p->players; k++) {
        if (!before[k])
            continue;
        int left = before[k] - second;
        g->units[k] = (uint16_t)(left > 0 ? left : 0);
        if (left > 0)
            survivor = k;
    }
    /* R5.5 merit for the survivor, per wiped-out enemy: coeff * e * min(1, e / s), counts at fire
     * time, in 0.01 units truncated. Mutual destruction pays nobody. Endgame doubles it (R1.3). */
    if (survivor != NO_PLAYER) {
        int64_t s = before[survivor], merit = 0;
        for (int k = 0; k < p->players; k++) {
            if (k == survivor || !before[k])
                continue;
            int64_t e = before[k];
            merit += e >= s ? (int64_t)p->merit_coeff * CENTI * e
                            : (int64_t)p->merit_coeff * CENTI * e * e / s;
        }
        w->score[survivor] += merit * mult_now(w, p);
        emit(out, EV_FIGHT, r, survivor, NO_PLAYER, (int32_t)merit);
    } else {
        emit(out, EV_FIGHT, r, NO_PLAYER, NO_PLAYER, 0);
    }
    g->standoff_since = -1; /* at most one side is left */
}

/* R7.2 step 3: attack arrivals, fire orders, and standoff timeouts. */
static void step_fights(World *w, const Map *m, const Params *p, Scratch *sc, Events *out)
{
    for (int r = 0; r < m->n; r++) {
        Region *g = &w->region[r];
        int only, n = sides_in(g, p->players, &only);
        if (n < 2) {
            g->standoff_since = -1;
            continue;
        }
        if (!sc->fight[r] && g->standoff_since < 0) {
            g->standoff_since = w->tick; /* 對峙 begins (R5.6) */
            emit(out, EV_STANDOFF, r, NO_PLAYER, NO_PLAYER, 0);
        }
        if (sc->fight[r] || w->tick - g->standoff_since >= p->standoff_ticks)
            resolve_fight(w, p, r, out);
    }
}

/* R2.9: where a refill unit appears. Own HQ if no other side is there, else an own
 * territory nobody stands in, else a random empty region. */
static int refill_spot(World *w, const Map *m, const Params *p, int k)
{
    int hq = m->hq[k];
    int only;
    if (w->region[hq].owner == k && sides_in(&w->region[hq], p->players, &only) == (w->region[hq].units[k] ? 1 : 0))
        return hq;
    for (int r = 0; r < m->n; r++)
        if (w->region[r].owner == k && region_empty(&w->region[r]))
            return r;
    int cand[MAX_R], nc = 0;
    for (int r = 0; r < m->n; r++)
        if (region_empty(&w->region[r]))
            cand[nc++] = r;
    return nc ? cand[rng_below(&w->rng, (uint32_t)nc)] : -1;
}

/* R7.2 step 4: capture, objects, refill, territory points. */
static void step_timers_and_score(World *w, const Map *m, const Params *p, Events *out)
{
    for (int r = 0; r < m->n; r++) {
        Region *g = &w->region[r];
        int side;
        if (sides_in(g, p->players, &side) != 1)
            continue; /* R2.8: timers run only while one side holds the region alone; else paused */

        int need = 0;
        if (m->type[r] != REGION_GENERAL && g->owner != side)
            need = p->capture_ticks;                      /* R2.2 (own territory never re-times) */
        else if (g->object == OBJ_RECRUIT)
            need = p->recruit_ticks;                      /* R2.6 */
        else if (g->object == OBJ_FILE && w->hand_count[side] < p->hand_max)
            need = p->file_ticks;                         /* R2.7: no timing with a full hand */
        if (!need)
            continue;

        if (g->timer_side != side) {                      /* R2.8: a different side restarts from zero */
            g->timer_side = (int8_t)side;
            g->timer_ticks = 0;
            if (need == p->capture_ticks && g->owner != NO_PLAYER && m->type[r] != REGION_GENERAL)
                emit(out, EV_ALERT, r, g->owner, NO_PLAYER, 0); /* R6.3 */
        }
        if (++g->timer_ticks < need)
            continue;

        if (m->type[r] != REGION_GENERAL) {
            g->owner = (int8_t)side;
            emit(out, EV_CAPTURE, r, side, NO_PLAYER, 0);
        } else if (g->object == OBJ_RECRUIT) {
            g->units[side] = (uint16_t)(g->units[side] + p->recruit_units);
            emit(out, EV_OBJECT_TAKEN, r, side, NO_PLAYER, OBJ_RECRUIT);
            g->object = OBJ_NONE;
        } else {
            w->hand_count[side]++; /* the card's kind comes privately from the server (5.4) */
            emit(out, EV_OBJECT_TAKEN, r, side, NO_PLAYER, OBJ_FILE);
            g->object = OBJ_NONE;
        }
        g->timer_side = NO_PLAYER;
        g->timer_ticks = 0;
    }

    /* R2.9 refill: below the floor, one unit per interval */
    if ((w->tick + 1) % p->refill_interval == 0) {
        for (int k = 0; k < p->players; k++) {
            int floor_ = w->region[m->hq[k]].owner == k ? p->hq_floor : 1;
            if (engine_total_units(w, k) >= floor_)
                continue;
            int r = refill_spot(w, m, p, k);
            if (r < 0)
                continue;
            w->region[r].units[k]++;
            emit(out, EV_REFILL, r, k, NO_PLAYER, 1);
        }
    }

    /* R2.4 territory points, paid once per second (every TICKS_PER_SEC ticks) */
    if ((w->tick + 1) % TICKS_PER_SEC == 0) {
        int mult = mult_now(w, p);
        for (int r = 0; r < m->n; r++) {
            int o = w->region[r].owner;
            if (o != NO_PLAYER && m->type[r] != REGION_GENERAL)
                w->score[o] += (int64_t)p->territory_centi * mult;
        }
    }
}

/* R7.2 step 5: R2.5 object spawn, on the shared RNG. The interval halves in the endgame (R1.3). */
static void step_spawn(World *w, const Map *m, const Params *p, Events *out)
{
    if (w->tick + 1 < w->next_object_tick)
        return;
    int interval = in_endgame(w, p) ? p->object_interval / 2 : p->object_interval;
    w->next_object_tick = w->tick + 1 + (interval > 0 ? interval : 1);

    int count = 0, cand[MAX_R], nc = 0;
    for (int r = 0; r < m->n; r++) {
        if (w->region[r].object)
            count++;
        else if (m->type[r] == REGION_GENERAL && region_empty(&w->region[r]))
            cand[nc++] = r; /* 無人: no units and no object */
    }
    if (count >= p->max_objects || nc == 0)
        return;
    int r = cand[rng_below(&w->rng, (uint32_t)nc)];
    uint32_t roll = rng_below(&w->rng, (uint32_t)(p->ratio_recruit + p->ratio_file));
    w->region[r].object = roll < (uint32_t)p->ratio_recruit ? OBJ_RECRUIT : OBJ_FILE;
    emit(out, EV_OBJECT_SPAWN, r, NO_PLAYER, NO_PLAYER, w->region[r].object);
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
    Scratch sc;
    memset(&sc, 0, sizeof sc);
    filter_input(w, m, p, in, &ok, out);
    sc.in = &ok;
    step_commands(w, m, p, &sc, out);
    step_arrivals(w, m, p, &sc, out);
    step_fights(w, m, p, &sc, out);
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
