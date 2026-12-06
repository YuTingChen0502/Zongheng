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
    for (int k = 0; k < MAX_P; k++) {
        w->line[k] = -1;
        w->intent[k].leader = NO_PLAYER;
        w->alliance[k].march = -1;
    }
    for (int i = 0; i < MAX_MARCH; i++)
        w->march[i].follow = -1;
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

static bool region_empty(const Region *g)
{
    for (int k = 0; k < MAX_P; k++)
        if (g->units[k])
            return false;
    return true;
}

/* ---------- alliances and sides (R4, glossary 一方) ---------- */

int engine_alliance_at(const World *w, int r, int k)
{
    for (int i = 0; i < MAX_P; i++) {
        const Alliance *al = &w->alliance[i];
        if (!al->used || al->region != r)
            continue;
        if (al->leader == k)
            return i;
        for (int j = 0; j < al->nmembers; j++)
            if (al->members[j] == k)
                return i;
    }
    return -1;
}

int engine_side_of(const World *w, int r, int k)
{
    int a = engine_alliance_at(w, r, k);
    return a >= 0 ? w->alliance[a].leader : k;
}

/* Units per side in region r (indexed by side leader), skipping units that arrived peacefully
 * this tick when `peace` is given (R5.2). Returns the number of sides with units. */
static int side_counts(const World *w, int r, int players, const uint16_t *peace, int count[MAX_P])
{
    int n = 0;
    memset(count, 0, sizeof(int) * MAX_P);
    for (int k = 0; k < players; k++) {
        int u = w->region[r].units[k] - (peace ? peace[k] : 0);
        if (u > 0)
            count[engine_side_of(w, r, k)] += u;
    }
    for (int s = 0; s < players; s++)
        n += count[s] > 0;
    return n;
}

/* Number of sides in a region, and the only side if there is exactly one. */
static int sides_in(const World *w, int r, int players, int *only)
{
    int count[MAX_P];
    int n = side_counts(w, r, players, NULL, count);
    *only = NO_PLAYER;
    if (n == 1)
        for (int s = 0; s < players; s++)
            if (count[s])
                *only = s;
    return n;
}

static bool in_side(const World *w, int r, int side, int k)
{
    return w->region[r].units[k] > 0 && engine_side_of(w, r, k) == side;
}

static void remove_member(Alliance *al, int j)
{
    memmove(&al->members[j], &al->members[j + 1], (size_t)(al->nmembers - j - 1));
    al->nmembers--;
}

/* R4.5 succession: the member with the most units takes over; ties go to the earlier
 * joiner (members[] is in join order). Dissolves the alliance if nobody is left. */
static void succeed(World *w, int a, Events *out)
{
    Alliance *al = &w->alliance[a];
    int best = -1, best_units = 0;
    for (int j = 0; j < al->nmembers; j++) {
        int u = w->region[al->region].units[al->members[j]];
        if (u > best_units) {
            best = j;
            best_units = u;
        }
    }
    if (best < 0 || al->nmembers < 2) { /* nobody, or one player alone is not an alliance */
        memset(al, 0, sizeof *al);
        al->march = -1;
        return;
    }
    al->leader = al->members[best];
    remove_member(al, best);
    emit(out, EV_LEADER, al->region, al->leader, NO_PLAYER, 0);
}

/* Drop members with no units left in the region, replace a leader with none (R4.5),
 * and dissolve alliances of one. Run after anything that can wipe units out. */
static void tidy_alliances(World *w, Events *out)
{
    for (int a = 0; a < MAX_P; a++) {
        Alliance *al = &w->alliance[a];
        if (!al->used || al->region == MARCHING)
            continue;
        for (int j = al->nmembers - 1; j >= 0; j--)
            if (!w->region[al->region].units[al->members[j]])
                remove_member(al, j);
        if (!w->region[al->region].units[al->leader])
            succeed(w, a, out);
        else if (al->nmembers == 0) {
            memset(al, 0, sizeof *al);
            al->march = -1;
        }
    }
}

static int new_alliance(World *w, int r, int leader)
{
    for (int a = 0; a < MAX_P; a++)
        if (!w->alliance[a].used) {
            Alliance *al = &w->alliance[a];
            memset(al, 0, sizeof *al);
            al->used = true;
            al->region = (uint8_t)r;
            al->leader = (uint8_t)leader;
            al->march = -1;
            return a;
        }
    return -1;
}

/* R4.2 / R4.3: k (not yet allied in r) joins the side led by `side` in r, if that leader allows it. */
static bool try_join(World *w, int r, int k, int side, Events *out)
{
    if (engine_alliance_at(w, r, k) >= 0 || !in_side(w, r, side, side) || side == k)
        return false;
    bool ok = (w->allow[side] >> k) & 1;
    emit(out, EV_JOIN, r, k, side, ok);
    if (!ok)
        return false;
    int a = engine_alliance_at(w, r, side);
    if (a < 0)
        a = new_alliance(w, r, side);
    if (a < 0)
        return false;
    Alliance *al = &w->alliance[a];
    al->members[al->nmembers++] = (uint8_t)k;
    return true;
}

/* R4.7 defection: k's units leave every alliance and stay where they are. Marching
 * members defect on arrival (marked here, handled in step 2). */
static void defect(World *w, int k, Events *out)
{
    for (int a = 0; a < MAX_P; a++) {
        Alliance *al = &w->alliance[a];
        if (!al->used)
            continue;
        if (al->region == MARCHING) {
            for (int i = 0; i < MAX_MARCH; i++) {
                March *mv = &w->march[i];
                if (mv->used && mv->player == k && (i == al->march || mv->follow == al->march))
                    mv->defected = true;
            }
            continue;
        }
        bool hit = false;
        if (al->leader == k) {
            emit(out, EV_DEFECT, al->region, k, NO_PLAYER, 0);
            succeed(w, a, out); /* R4.5: the leader defecting hands the alliance over */
            continue;
        }
        for (int j = 0; j < al->nmembers; j++)
            if (al->members[j] == k) {
                remove_member(al, j);
                hit = true;
                break;
            }
        if (hit) {
            emit(out, EV_DEFECT, al->region, k, al->leader, 0);
            if (al->nmembers == 0) {
                memset(al, 0, sizeof *al);
                al->march = -1;
            }
        }
    }
}

/* ---------- R6.4 secret lines: only who talks to whom lives in the world ---------- */

static void line_cmd(World *w, int k, const Cmd *c, Events *out)
{
    int peer = c->u.line.peer;
    if (c->u.line.open) {
        if (w->line[k] == peer)
            return;
        if (w->line[k] >= 0 || w->line[peer] >= 0) { /* one line at a time: busy */
            emit(out, EV_LINE_BUSY, -1, k, peer, 0);
            return;
        }
        w->line[k] = (int8_t)peer;
        w->line[peer] = (int8_t)k;
        emit(out, EV_LINE_OPEN, -1, k, peer, 0);
    } else if (w->line[k] == peer) {
        w->line[k] = -1;
        w->line[peer] = -1;
        emit(out, EV_LINE_CLOSE, -1, k, peer, 0);
    }
}

/* Per-tick scratch passed between the R7.2 steps. */
typedef struct {
    bool fight[MAX_R];             /* attack arrival, ordered fire, standoff timeout */
    uint16_t peace[MAX_R][MAX_P];  /* units that arrived peacefully this tick: not in this tick's fight (R5.2) */
    const TickInput *in;           /* reveals are processed in step 2 */
} Scratch;

static int free_march(const World *w)
{
    for (int j = 0; j < MAX_MARCH; j++)
        if (!w->march[j].used)
            return j;
    return -1;
}

/* R3.2 departure; a leader takes the alliance's members along (R4.4). */
static void depart(World *w, const Params *p, int k, const Cmd *c, Events *out)
{
    int from = c->u.depart.from;
    Region *g = &w->region[from];
    int slot = free_march(w);
    if (c->u.depart.count > g->units[k] || slot < 0) {
        /* a second departure this tick took the units already, or the march table is full */
        emit(out, EV_INVALID_CMD, from, k, NO_PLAYER, c->op);
        return;
    }
    int a = engine_alliance_at(w, from, k);
    bool leading = a >= 0 && w->alliance[a].leader == k;

    March *mv = &w->march[slot];
    memset(mv, 0, sizeof *mv);
    mv->used = true;
    mv->depart_id = c->u.depart.depart_id;
    mv->player = (uint8_t)k;
    mv->from = (uint8_t)from;
    mv->count = c->u.depart.count;
    mv->arrive_tick = w->tick + p->march_ticks;
    mv->dest = -1;
    mv->follow = -1;
    memcpy(mv->commit, c->u.depart.commit, COMMIT_LEN);
    g->units[k] = (uint16_t)(g->units[k] - c->u.depart.count);
    emit(out, EV_DEPART, from, k, NO_PLAYER, mv->count);

    if (!leading)
        return; /* a member moving on its own leaves the alliance with the moved units (R4.4) */
    Alliance *al = &w->alliance[a];
    for (int j = 0; j < al->nmembers; j++) {
        int mk = al->members[j];
        int f = free_march(w);
        if (f < 0 || !g->units[mk])
            continue;
        March *fv = &w->march[f];
        memset(fv, 0, sizeof *fv);
        fv->used = true;
        fv->player = (uint8_t)mk;
        fv->from = (uint8_t)from;
        fv->count = g->units[mk];
        fv->arrive_tick = mv->arrive_tick;
        fv->dest = -1;
        fv->follow = (int16_t)slot;
        g->units[mk] = 0;
        emit(out, EV_DEPART, from, mk, NO_PLAYER, fv->count);
    }
    /* the alliance travels; the leader's remaining units stay behind on their own */
    al->region = MARCHING;
    al->march = (int16_t)slot;
}

/* R7.2 step 1: allow list -> defect -> same-region join -> secret line -> card -> depart.
 * Each kind is applied for every player (lowest id first, R7.3) before the next kind. */
static void step_commands(World *w, const Map *m, const Params *p, Scratch *sc, Events *out)
{
    (void)m;
    const TickInput *in = sc->in;
    static const uint8_t order[] = {CMD_ALLOW, CMD_DEFECT, CMD_JOIN, CMD_LINE, CMD_CARD, CMD_DEPART, CMD_FIRE};
    for (size_t o = 0; o < sizeof order; o++) {
        for (int k = 0; k < p->players; k++) {
            for (int i = 0; i < in->ncmd[k]; i++) {
                const Cmd *c = &in->cmd[k][i];
                if (c->op != order[o])
                    continue;
                switch (c->op) {
                case CMD_ALLOW: /* R4.1; already-joined members are not affected */
                    if (c->u.allow.add)
                        w->allow[k] |= 1u << c->u.allow.player;
                    else
                        w->allow[k] &= ~(1u << c->u.allow.player);
                    break;
                case CMD_DEFECT:
                    defect(w, k, out);
                    break;
                case CMD_JOIN: { /* R4.2: same region joins now; otherwise on arrival there */
                    int r = c->u.join.region;
                    if (w->region[r].units[k] > 0) {
                        try_join(w, r, k, engine_side_of(w, r, c->u.join.leader), out);
                    } else {
                        w->intent[k].leader = (int8_t)c->u.join.leader;
                        w->intent[k].region = (uint8_t)r;
                    }
                    break;
                }
                case CMD_LINE:
                    line_cmd(w, k, c, out);
                    break;
                case CMD_CARD: /* R6.6: one card is spent; its kind and target travel via the server (5.5) */
                    if (w->hand_count[k] > 0) {
                        w->hand_count[k]--;
                        emit(out, EV_CARD_USED, -1, k, NO_PLAYER, 0);
                    }
                    break;
                case CMD_DEPART:
                    depart(w, p, k, c, out);
                    break;
                case CMD_FIRE: { /* R5.1: only meaningful in a standoff */
                    int only, r = c->u.fire.region;
                    if (w->region[r].units[k] > 0 && sides_in(w, r, p->players, &only) >= 2)
                        sc->fight[r] = true;
                    break;
                }
                }
            }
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

/* R3.5: where an own march (not a follower) ends up: the revealed destination if it checks out. */
static int reveal_dest(const World *w, const Map *m, const Scratch *sc, const March *mv, Events *out)
{
    const Cmd *rv = find_reveal(sc->in, mv->player, mv->depart_id);
    if (rv && map_adjacent(m, mv->from, rv->u.reveal.dest)) {
        uint8_t h[COMMIT_LEN];
        engine_commit(rv->u.reveal.dest, rv->u.reveal.nonce, mv->depart_id, h);
        if (memcmp(h, mv->commit, COMMIT_LEN) == 0)
            return rv->u.reveal.dest;
    }
    (void)w;
    emit(out, EV_REVEAL_FAIL, mv->from, mv->player, NO_PLAYER, mv->count);
    return mv->from;
}

/* One player's units land in `dest` (R3.6). `group_side` >= 0 for a travelling alliance. */
static void land(World *w, const Params *p, Scratch *sc, int k, int count, int dest, bool peaceful, Events *out)
{
    Region *g = &w->region[dest];
    int only;
    bool own = g->units[k] > 0;
    bool empty = region_empty(g);
    bool joined = false;

    /* 2. peaceful arrival: a pending join intent for this region, or a defection in transit */
    if (!own && !peaceful && w->intent[k].region == dest && w->intent[k].leader >= 0 && !empty) {
        int side = engine_side_of(w, dest, w->intent[k].leader);
        g->units[k] = (uint16_t)(g->units[k] + count);
        joined = try_join(w, dest, k, side, out);
        if (!joined)
            g->units[k] = (uint16_t)(g->units[k] - count);
        peaceful = true;
    }
    if (w->intent[k].region == dest)
        w->intent[k].leader = NO_PLAYER;
    if (!joined)
        g->units[k] = (uint16_t)(g->units[k] + count);

    if (peaceful) {
        sc->peace[dest][k] = (uint16_t)(sc->peace[dest][k] + count); /* sits out this tick's fight */
    } else if (!own && !empty) {
        sc->fight[dest] = true;                                      /* 4. 進攻抵達 */
    }
    (void)p;
    (void)only;
    emit(out, EV_ARRIVE, dest, k, NO_PLAYER, count);
}

/* R7.2 step 2: reveal, then arrive per R3.6, in player order (R7.3) then march slot.
 * A travelling alliance lands together when its leader's march does. */
static void step_arrivals(World *w, const Map *m, const Params *p, Scratch *sc, Events *out)
{
    for (int k = 0; k < p->players; k++) {
        for (int i = 0; i < MAX_MARCH; i++) {
            March *mv = &w->march[i];
            if (!mv->used || mv->player != k || mv->arrive_tick != w->tick || mv->follow >= 0)
                continue;
            int dest = reveal_dest(w, m, sc, mv, out);

            int a = -1; /* is this the leader march of a travelling alliance? */
            for (int x = 0; x < MAX_P; x++)
                if (w->alliance[x].used && w->alliance[x].region == MARCHING && w->alliance[x].march == i)
                    a = x;

            if (a < 0) {
                land(w, p, sc, k, mv->count, dest, mv->defected, out);
                memset(mv, 0, sizeof *mv);
                mv->follow = -1;
                continue;
            }

            /* The group arrives as one side: was anyone not in the group already there? */
            Alliance *al = &w->alliance[a];
            bool in_group[MAX_P] = {false};
            in_group[al->leader] = !mv->defected;
            for (int j = 0; j < MAX_MARCH; j++)
                if (w->march[j].used && w->march[j].follow == i && !w->march[j].defected)
                    in_group[w->march[j].player] = true;
            bool others = false;
            for (int q = 0; q < p->players; q++)
                if (w->region[dest].units[q] && !in_group[q])
                    others = true;

            /* units go down; defectors land peacefully beside the group (R4.7) */
            int lead_units = 0;
            for (int j = 0; j < MAX_MARCH; j++) {
                March *fv = &w->march[j];
                if (!fv->used || (j != i && fv->follow != i))
                    continue;
                int q = fv->player;
                int a_there = engine_alliance_at(w, dest, q);
                if (a_there >= 0 && a_there != a)
                    defect(w, q, out); /* cannot be in two alliances in one region */
                w->region[dest].units[q] = (uint16_t)(w->region[dest].units[q] + fv->count);
                if (fv->defected)
                    sc->peace[dest][q] = (uint16_t)(sc->peace[dest][q] + fv->count);
                if (q == al->leader)
                    lead_units = fv->count;
                emit(out, EV_ARRIVE, dest, q, NO_PLAYER, fv->count);
            }
            (void)lead_units;

            /* rebuild membership from the non-defected travellers, keeping join order */
            Alliance old = *al;
            memset(al, 0, sizeof *al);
            al->used = true;
            al->region = (uint8_t)dest;
            al->march = -1;
            al->leader = old.leader;
            for (int j = 0; j < old.nmembers; j++)
                if (in_group[old.members[j]])
                    al->members[al->nmembers++] = old.members[j];
            if (!in_group[old.leader])
                succeed(w, a, out);
            else if (al->nmembers == 0) {
                memset(al, 0, sizeof *al);
                al->march = -1;
            }
            if (others)
                sc->fight[dest] = true; /* the group's arrival is an attack (R3.6.4) */

            for (int j = 0; j < MAX_MARCH; j++)
                if (w->march[j].used && (j == i || w->march[j].follow == i)) {
                    memset(&w->march[j], 0, sizeof w->march[j]);
                    w->march[j].follow = -1;
                }
        }
    }
}

/* Split `total` over members in proportion to weight[], rounding down; the remainder goes
 * one each starting from the leader, then in join order (R5.4 / R5.5). order[] lists the
 * side's players leader first. cap[] (optional) bounds each share. */
static void split(int64_t total, int n, const int *order, const int64_t *weight, int64_t wsum,
                  const int64_t *cap, int64_t *share)
{
    int64_t given = 0;
    for (int i = 0; i < n; i++) {
        share[i] = wsum ? total * weight[i] / wsum : 0;
        given += share[i];
    }
    for (int round = 0; given < total && round < 1000; round++)
        for (int i = 0; i < n && given < total; i++)
            if (!cap || share[i] < cap[i]) {
                share[i]++;
                given++;
            }
    (void)order;
}

/* The players of side s in region r, leader first, then members in join order. */
static int side_players(const World *w, int r, int s, int players, int *order)
{
    int n = 0;
    int a = engine_alliance_at(w, r, s);
    order[n++] = s;
    if (a >= 0)
        for (int j = 0; j < w->alliance[a].nmembers; j++)
            order[n++] = w->alliance[a].members[j];
    (void)players;
    return n;
}

/* R5.3-R5.5: every side loses as many units as the second-largest side has. */
static void resolve_fight(World *w, const Params *p, int r, const Scratch *sc, Events *out)
{
    int count[MAX_P];
    side_counts(w, r, p->players, sc->peace[r], count);
    int first = 0, second = 0;
    for (int s = 0; s < p->players; s++) {
        if (count[s] > first) {
            second = first;
            first = count[s];
        } else if (count[s] > second) {
            second = count[s];
        }
    }
    int survivor = NO_PLAYER;
    int order[MAX_P], n;
    int64_t at_fire[MAX_P] = {0}; /* each player's fighting units at fire time */
    for (int k = 0; k < p->players; k++)
        at_fire[k] = w->region[r].units[k] - sc->peace[r][k];

    for (int s = 0; s < p->players; s++) {
        if (!count[s])
            continue;
        int loss = count[s] < second ? count[s] : second;
        if (count[s] - loss > 0)
            survivor = s;
        /* R5.4 share the loss by fighting units, remainder from the leader in join order */
        n = side_players(w, r, s, p->players, order);
        int64_t wgt[MAX_P], cap[MAX_P], share[MAX_P];
        for (int i = 0; i < n; i++)
            wgt[i] = cap[i] = at_fire[order[i]];
        split(loss, n, order, wgt, count[s], cap, share);
        for (int i = 0; i < n; i++)
            w->region[r].units[order[i]] = (uint16_t)(w->region[r].units[order[i]] - share[i]);
    }

    /* R5.5 merit for the surviving side, per wiped-out enemy side: coeff * e * min(1, e / s),
     * at fire-time counts, in 0.01 units truncated; shared by fire-time units. Endgame doubles it. */
    if (survivor != NO_PLAYER) {
        int64_t s = count[survivor], merit = 0;
        for (int e_side = 0; e_side < p->players; e_side++) {
            if (e_side == survivor || !count[e_side])
                continue;
            int64_t e = count[e_side];
            merit += e >= s ? (int64_t)p->merit_coeff * CENTI * e
                            : (int64_t)p->merit_coeff * CENTI * e * e / s;
        }
        merit *= mult_now(w, p);
        n = side_players(w, r, survivor, p->players, order);
        int64_t wgt[MAX_P], share[MAX_P];
        for (int i = 0; i < n; i++)
            wgt[i] = at_fire[order[i]] > 0 ? at_fire[order[i]] : 0;
        split(merit, n, order, wgt, s, NULL, share);
        for (int i = 0; i < n; i++)
            w->score[order[i]] += share[i];
        emit(out, EV_FIGHT, r, survivor, NO_PLAYER, (int32_t)merit);
    } else {
        emit(out, EV_FIGHT, r, NO_PLAYER, NO_PLAYER, 0);
    }
    w->region[r].standoff_since = -1;
    tidy_alliances(w, out);
}

/* R7.2 step 3: attack arrivals, fire orders, and standoff timeouts. */
static void step_fights(World *w, const Map *m, const Params *p, Scratch *sc, Events *out)
{
    tidy_alliances(w, out);
    for (int r = 0; r < m->n; r++) {
        Region *g = &w->region[r];
        int count[MAX_P];
        int fighting = side_counts(w, r, p->players, sc->peace[r], count);
        if (sc->fight[r] && fighting >= 2)
            resolve_fight(w, p, r, sc, out);
        else if (g->standoff_since >= 0 && w->tick - g->standoff_since >= p->standoff_ticks && fighting >= 2)
            resolve_fight(w, p, r, sc, out); /* R5.1: standoff ran out */

        /* whatever is left: two or more sides without a fight is a standoff (R5.6) */
        int only;
        if (sides_in(w, r, p->players, &only) >= 2) {
            if (g->standoff_since < 0) {
                g->standoff_since = w->tick;
                emit(out, EV_STANDOFF, r, NO_PLAYER, NO_PLAYER, 0);
            }
        } else {
            g->standoff_since = -1;
        }
    }
}

/* R2.9: where a refill unit appears. Own HQ if no other side is there, else an own
 * territory nobody stands in, else a random empty region. */
static int refill_spot(World *w, const Map *m, const Params *p, int k)
{
    int hq = m->hq[k];
    bool others = false;
    for (int q = 0; q < p->players; q++)
        if (w->region[hq].units[q] && engine_side_of(w, hq, q) != engine_side_of(w, hq, k))
            others = true;
    if (w->region[hq].owner == k && !others)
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

/* R7.2 step 4: capture, objects, refill, territory points. Spoils go to the leader (R4.6). */
static void step_timers_and_score(World *w, const Map *m, const Params *p, Events *out)
{
    for (int r = 0; r < m->n; r++) {
        Region *g = &w->region[r];
        int side;
        if (sides_in(w, r, p->players, &side) != 1)
            continue; /* R2.8: timers run only while one side holds the region alone; else paused */

        int need = 0;
        bool owner_inside = g->owner != NO_PLAYER && in_side(w, r, side, g->owner);
        if (m->type[r] != REGION_GENERAL && !owner_inside)
            need = p->capture_ticks;                      /* R2.2: teammates never take your territory */
        else if (g->object == OBJ_RECRUIT)
            need = p->recruit_ticks;                      /* R2.6 */
        else if (g->object == OBJ_FILE && w->hand_count[side] < p->hand_max)
            need = p->file_ticks;                         /* R2.7: no timing with a full hand */
        if (!need)
            continue;

        if (g->timer_side != side) { /* R2.8: a different side (or a new leader) restarts from zero */
            g->timer_side = (int8_t)side;
            g->timer_ticks = 0;
            if (need == p->capture_ticks && g->owner != NO_PLAYER && m->type[r] != REGION_GENERAL)
                emit(out, EV_ALERT, r, g->owner, NO_PLAYER, 0); /* R6.3 */
        }
        if (++g->timer_ticks < need)
            continue;

        if (m->type[r] != REGION_GENERAL && !owner_inside) {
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
        if (in->went_offline[k] && !in->went_online[k] && !w->offline[k]) { /* both: no change */
            w->offline[k] = true; /* R7.4: offline players' commands are ignored */
            if (w->line[k] >= 0) { /* nobody is left on the other end */
                w->line[w->line[k]] = -1;
                w->line[k] = -1;
            }
        }
    for (int k = 0; k < p->players; k++)
        if (in->went_online[k] && !in->went_offline[k])
            w->offline[k] = false; /* rejoin: its units never left (R7.4), its commands count again */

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
        fnv(&h, &mv->follow, sizeof mv->follow);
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
        fnv(&h, &al->march, sizeof al->march);
    }
    fnv(&h, w->score, sizeof w->score);
    fnv(&h, w->hand_count, sizeof w->hand_count);
    fnv(&h, w->offline, sizeof w->offline);
    fnv(&h, &w->next_object_tick, sizeof w->next_object_tick);
    fnv(&h, w->allow, sizeof w->allow);
    fnv(&h, w->line, sizeof w->line);
    for (int k = 0; k < MAX_P; k++) {
        fnv(&h, &w->intent[k].leader, sizeof w->intent[k].leader);
        fnv(&h, &w->intent[k].region, sizeof w->intent[k].region);
    }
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
