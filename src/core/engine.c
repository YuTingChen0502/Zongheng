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

int engine_garrison(const Map *m, const Params *p, int r)
{
    if (r < 0 || r >= m->n || m->type[r] != REGION_NEUTRAL)
        return 0;
    int gar = m->kind[r] == KIND_CITY ? p->city_garrison : m->trait[r] == TRAIT_RICH ? p->rich_garrison
                                                                                    : p->neutral_units;
    gar += m->bonus[r];
    return gar > 0 ? gar : 0;
}

int engine_hold_pct(const Map *m, const Params *p, int r)
{
    int pct = 100;
    if (r >= 0 && r < m->n && m->kind[r] == KIND_PASS)
        pct = p->pass_defense_pct; /* R2.11 */
    else if (r >= 0 && r < m->n && m->trait[r] == TRAIT_FORT)
        pct = p->fort_defense_pct; /* R2.13 */
    return pct > 100 ? pct : 100;
}

int engine_score_mult(const Map *m, const Params *p, int r)
{
    int k = 1;
    if (r >= 0 && r < m->n && m->kind[r] == KIND_CITY)
        k = p->city_score_mult; /* R2.12 */
    else if (r >= 0 && r < m->n && m->trait[r] == TRAIT_RICH)
        k = p->rich_score_mult; /* R2.13 */
    return k > 1 ? k : 1;
}

int engine_spawn_mult(const Map *m, const Params *p, int r)
{
    int k = 1;
    if (r >= 0 && r < m->n && m->kind[r] == KIND_CITY)
        k = p->city_spawn_mult; /* R2.12 */
    return k > 1 ? k : 1;
}

int engine_unit_cap(const Map *m, const Params *p, int r)
{
    if (r >= 0 && r < m->n && m->trait[r] == TRAIT_BARRACKS)
        return p->barracks_cap; /* R2.13 */
    return p->city_cap;
}

void engine_init(World *w, const Map *m, const Params *p, uint64_t seed)
{
    memset(w, 0, sizeof *w); /* also zeroes padding, keeping memcmp meaningful */
    rng_seed(&w->rng, seed);
    for (int r = 0; r < MAX_R; r++) {
        w->region[r].owner = NO_PLAYER;
        if (r < m->n && m->type[r] == REGION_NEUTRAL)
            w->region[r].neutral_units = (uint16_t)engine_garrison(m, p, r);
    }
    for (int k = 0; k < p->players; k++) {
        int hq = m->hq[k];
        w->region[hq].owner = (int8_t)k;               /* R1.2 */
        int su = p->start_units + m->bonus[hq]; /* map balance bonus, e.g. 曹操 in 三國鼎立 */
        w->region[hq].units[k] = (uint16_t)(su > 1 ? su : 1);
        w->region[hq].neutral_units = 0;
    }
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
    if (!valid_player(p, player) || w->offline[player] || w->eliminated[player])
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
    case CMD_LINE:
        return valid_player(p, c->u.line.peer) && c->u.line.peer != player;
    case CMD_CARD:
        return w->hand_count[player] > 0;
    default:
        return false;
    }
}

bool engine_match_over(const World *w, const Params *p)
{
    if (w->tick >= p->match_ticks)
        return true;
    if (p->players <= 1)
        return false;
    int alive = 0;
    for (int k = 0; k < p->players; k++)
        if (!w->eliminated[k])
            alive++;
    return alive <= 1;
}

int engine_hq_protected(const World *w, const Map *m, const Params *p, int r)
{
    if (r < 0 || r >= m->n || w->tick >= p->hq_protect_ticks || m->type[r] != REGION_HQ)
        return NO_PLAYER;
    int owner = m->hq_of[r];
    return owner >= 0 && w->region[r].owner == owner ? owner : NO_PLAYER;
}

/* R2.10: may player k's march land in dest? Only the owner of a protected HQ, or someone the
 * owner's side lets join on arrival (R4.2). Others are turned back to where they set out. */
static bool hq_lets_in(const World *w, const Map *m, const Params *p, int k, int dest)
{
    int owner = engine_hq_protected(w, m, p, dest);
    return owner == NO_PLAYER || owner == k || engine_allied(w, owner, k); /* R4.1: allies are let in */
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
    if (g->neutral_units)
        return false;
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

bool engine_allied(const World *w, int a, int b)
{
    return a != b && a >= 0 && b >= 0 && a < MAX_P && b < MAX_P && ((w->allow[a] >> b) & 1);
}

/* R4.1: a and b become allies, and with them everyone either was allied with (one camp). */
static void ally(World *w, int a, int b, int r, Events *out)
{
    uint32_t camp = w->allow[a] | w->allow[b] | (1u << a) | (1u << b);
    for (int k = 0; k < MAX_P; k++)
        if ((camp >> k) & 1)
            w->allow[k] = camp & ~(1u << k);
    emit(out, EV_JOIN, r, a, b, 1);
}

static void add_member(Alliance *al, int k)
{
    for (int j = 0; j < al->nmembers; j++)
        if (al->members[j] == k)
            return;
    al->members[al->nmembers++] = (uint8_t)k;
}

/* R4.2: allies' units in one castle are one side. The castle's owner leads it when there,
 * otherwise an existing leader, otherwise whoever has the most units (lowest id on ties). */
static void merge_allies(World *w, int r)
{
    const Region *g = &w->region[r];
    uint32_t done = 0;
    for (int k = 0; k < MAX_P; k++) {
        if (!g->units[k] || ((done >> k) & 1))
            continue;
        uint32_t group = 1u << k;
        for (int j = k + 1; j < MAX_P; j++)
            if (g->units[j] && engine_allied(w, k, j))
                group |= 1u << j;
        done |= group;
        if (!(group & (group - 1)))
            continue; /* alone here */
        int a = -1;
        for (int j = 0; j < MAX_P && a < 0; j++)
            if (((group >> j) & 1) && engine_alliance_at(w, r, j) >= 0 && w->alliance[engine_alliance_at(w, r, j)].leader == j)
                a = engine_alliance_at(w, r, j);
        int owner = g->owner;
        bool owner_in = owner >= 0 && ((group >> owner) & 1);
        if (a < 0) {
            int lead = owner_in ? owner : -1;
            for (int j = 0; j < MAX_P && !owner_in; j++)
                if (((group >> j) & 1) && (lead < 0 || g->units[j] > g->units[lead]))
                    lead = j;
            a = new_alliance(w, r, lead);
            if (a < 0)
                continue;
        }
        Alliance *al = &w->alliance[a];
        for (int j = 0; j < MAX_P; j++) { /* fold any other alliance of the group here into this one */
            if (!((group >> j) & 1) || j == al->leader)
                continue;
            int b = engine_alliance_at(w, r, j);
            if (b >= 0 && b != a) {
                memset(&w->alliance[b], 0, sizeof w->alliance[b]);
                w->alliance[b].march = -1;
            }
            add_member(al, j);
        }
        if (owner_in && al->leader != owner) { /* the owner of the castle leads in it */
            for (int j = 0; j < al->nmembers; j++)
                if (al->members[j] == owner) {
                    remove_member(al, j);
                    break;
                }
            add_member(al, al->leader);
            al->leader = (uint8_t)owner;
        }
    }
}

bool engine_asking(const World *w, int k, int to)
{
    return k >= 0 && k < MAX_P && to >= 0 && to < MAX_P && w->ask_until[k] > w->tick && w->intent[k].leader == to &&
           !((w->allow[to] >> k) & 1);
}

/* R4.8: k's request lapses (time is up, or the two armies fought): until it is allowed they are enemies. */
static void ask_end(World *w, int k, Events *out)
{
    if (w->ask_until[k] == 0)
        return;
    int to = w->intent[k].leader;
    w->ask_until[k] = 0;
    if (to >= 0 && !((w->allow[to] >> k) & 1)) {
        emit(out, EV_ASK, w->intent[k].region, k, to, 0);
        w->intent[k].leader = NO_PLAYER;
    }
}

/* Per-tick scratch passed between the R7.2 steps. */
typedef struct {
    bool fight[MAX_R];             /* attack arrival, defection, or forced clash */
    uint16_t peace[MAX_R][MAX_P];  /* marching defectors sit out wave 1, fight wave 2 (R4.7) */
    uint32_t defector_mask[MAX_R]; /* players who defected in/at region r this tick (no merit) */
    const TickInput *in;           /* reveals are processed in step 2 */
} Scratch;

/* R4.7 defection: k's units leave every alliance and stay where they are. Marching
 * members defect on arrival (marked here, handled in step 2). */
static void defect(World *w, const Params *p, int k, Scratch *sc, Events *out)
{
    for (int j = 0; j < MAX_P; j++) /* R4.7: defecting breaks every pact, all over the map */
        w->allow[j] &= ~(1u << k);
    w->allow[k] = 0;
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
        int r = al->region;
        if (al->leader == k) {
            emit(out, EV_DEFECT, r, k, NO_PLAYER, 0);
            w->exposed_until[k] = w->tick + p->defect_expose_ticks;
            if (sc) {
                sc->fight[r] = true;
                sc->defector_mask[r] |= 1u << k;
            }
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
            emit(out, EV_DEFECT, r, k, al->leader, 0);
            w->exposed_until[k] = w->tick + p->defect_expose_ticks;
            if (sc) {
                sc->fight[r] = true;
                sc->defector_mask[r] |= 1u << k;
            }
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

/* secret-line command */

static int free_march(const World *w)
{
    for (int j = 0; j < MAX_MARCH; j++)
        if (!w->march[j].used)
            return j;
    return -1;
}

/* R3.2 departure. */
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

    /* R4.4: everyone moves only their own units; allies stay friends wherever they meet */
}

/* R7.2 step 1: allow list -> defect -> same-region join -> secret line -> card -> depart.
 * Each kind is applied for every player (lowest id first, R7.3) before the next kind. */
static void step_commands(World *w, const Map *m, const Params *p, Scratch *sc, Events *out)
{
    (void)m;
    const TickInput *in = sc->in;
    static const uint8_t order[] = {CMD_ALLOW, CMD_DEFECT, CMD_JOIN, CMD_LINE, CMD_CARD, CMD_DEPART};
    for (int k = 0; k < p->players; k++) /* R4.8: unanswered requests lapse */
        if (w->ask_until[k] && w->tick >= w->ask_until[k])
            ask_end(w, k, out);
    for (size_t o = 0; o < sizeof order; o++) {
        for (int k = 0; k < p->players; k++) {
            for (int i = 0; i < in->ncmd[k]; i++) {
                const Cmd *c = &in->cmd[k][i];
                if (c->op != order[o])
                    continue;
                switch (c->op) {
                case CMD_ALLOW: { /* R4.8: granting a request makes allies; nothing else changes a pact */
                    int a = c->u.allow.player;
                    if (c->u.allow.add && engine_asking(w, a, k)) {
                        int r = w->intent[a].region;
                        w->ask_until[a] = 0;
                        w->intent[a].leader = NO_PLAYER;
                        ally(w, a, k, r, out);
                    }
                    break;
                }
                case CMD_DEFECT:
                    defect(w, p, k, sc, out);
                    break;
                case CMD_JOIN: { /* R4.8: ask a player to become allies; the region only places the news */
                    int r = c->u.join.region;
                    int to = c->u.join.leader;
                    if (to == k || engine_allied(w, k, to))
                        break; /* already friends everywhere */
                    if (w->ask_until[k])
                        ask_end(w, k, out); /* one request at a time: a new one replaces the old */
                    if (engine_asking(w, to, k)) { /* both asked each other */
                        w->ask_until[to] = 0;
                        w->intent[to].leader = NO_PLAYER;
                        ally(w, k, to, r, out);
                        break;
                    }
                    w->intent[k].leader = (int8_t)to;
                    w->intent[k].region = (uint8_t)r;
                    w->ask_until[k] = w->tick + p->ask_ticks;
                    emit(out, EV_ASK, r, k, to, 1);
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

/* One player's units land in `dest` (R3.6). */
static void land(World *w, const Params *p, Scratch *sc, int k, int count, int dest, bool defected, Events *out)
{
    Region *g = &w->region[dest];
    bool own = g->units[k] > 0;
    bool empty = region_empty(g);

    g->units[k] = (uint16_t)(g->units[k] + count);
    if (!defected)
        merge_allies(w, dest); /* R4.2: allies here take us in */
    int only;
    int sides = sides_in(w, dest, p->players, &only);
    if (defected) {
        w->exposed_until[k] = w->tick + p->defect_expose_ticks;
        emit(out, EV_DEFECT, dest, k, NO_PLAYER, 0);
        sc->defector_mask[dest] |= 1u << k;
        sc->peace[dest][k] = (uint16_t)(sc->peace[dest][k] + count); /* sits out wave 1, fights wave 2 */
    } else if ((!own && !empty && sides >= 2) || g->neutral_units > 0) {
        sc->fight[dest] = true;                                      /* 4. 進攻抵達 */
    }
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

            int owner = engine_hq_protected(w, m, p, dest); /* R2.10: protected HQ */
            if (owner != NO_PLAYER && dest != mv->from) {
                bool in = a < 0 ? hq_lets_in(w, m, p, k, dest) : k == owner && !mv->defected;
                for (int j = 0; a >= 0 && j < MAX_MARCH && !in; j++)
                    in = w->march[j].used && w->march[j].follow == i && w->march[j].player == owner &&
                         !w->march[j].defected;
                if (!in) {
                    emit(out, EV_HQ_BLOCKED, dest, k, owner, mv->count);
                    dest = mv->from;
                }
            }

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
            bool others = w->region[dest].neutral_units > 0;
            for (int q = 0; q < p->players; q++)
                if (w->region[dest].units[q] && !in_group[q])
                    others = true;

            /* units go down; marching defectors sit out wave 1 and fight wave 2 (R4.7) */
            for (int j = 0; j < MAX_MARCH; j++) {
                March *fv = &w->march[j];
                if (!fv->used || (j != i && fv->follow != i))
                    continue;
                int q = fv->player;
                int a_there = engine_alliance_at(w, dest, q);
                if (a_there >= 0 && a_there != a)
                    defect(w, p, q, sc, out); /* cannot be in two alliances in one region */
                w->region[dest].units[q] = (uint16_t)(w->region[dest].units[q] + fv->count);
                if (fv->defected) {
                    w->exposed_until[q] = w->tick + p->defect_expose_ticks;
                    emit(out, EV_DEFECT, dest, q, NO_PLAYER, 0);
                    sc->defector_mask[dest] |= 1u << q;
                    sc->peace[dest][q] = (uint16_t)(sc->peace[dest][q] + fv->count);
                }
                emit(out, EV_ARRIVE, dest, q, NO_PLAYER, fv->count);
            }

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

/* R5.3-R5.6: every side (including neutral garrison) loses effective strength equal to the
 * second-largest side. When an HQ's original owner still owns and fights in it, that side
 * fights at hq_defense_pct% effective strength (100 = no bonus). Whoever holds a pass (R2.11) or a
 * 要塞 (R2.13) - the owner's side, or the neutral garrison - fights at engine_hold_pct(). */
static void resolve_fight(World *w, const Map *m, const Params *p, int r, const uint16_t peace[MAX_P],
                          uint32_t defector_mask, Events *out)
{
    Region *g = &w->region[r];
    int count[MAX_P];
    side_counts(w, r, p->players, peace, count);

    int hq_pct = p->hq_defense_pct > 100 ? p->hq_defense_pct : 100;
    int def_side = NO_PLAYER;
    if (hq_pct > 100 && m->type[r] == REGION_HQ && m->hq_of[r] >= 0 && g->owner == m->hq_of[r]) {
        int o_side = engine_side_of(w, r, g->owner);
        if (count[o_side] > 0)
            def_side = o_side;
    }
    int pass_pct = engine_hold_pct(m, p, r);
    int def_pct = hq_pct;
    if (def_side == NO_PLAYER && pass_pct > 100 && g->owner >= 0 && g->owner < p->players) {
        int o_side = engine_side_of(w, r, g->owner);
        if (count[o_side] > 0) {
            def_side = o_side;
            def_pct = pass_pct;
        }
    }

    int mult[MAX_P];
    int64_t eff[MAX_P];
    int64_t first_eff = 0, second_eff = 0;
    for (int s = 0; s < p->players; s++) {
        mult[s] = (s == def_side) ? def_pct : 100;
        eff[s] = (int64_t)count[s] * mult[s];
        if (eff[s] > first_eff) {
            second_eff = first_eff;
            first_eff = eff[s];
        } else if (eff[s] > second_eff) {
            second_eff = eff[s];
        }
    }
    int neutral = g->neutral_units;
    int nmult = pass_pct;
    int64_t neutral_eff = (int64_t)neutral * nmult;
    if (neutral_eff > first_eff) {
        second_eff = first_eff;
        first_eff = neutral_eff;
    } else if (neutral_eff > second_eff) {
        second_eff = neutral_eff;
    }

    int survivor = NO_PLAYER;
    int order[MAX_P], n;
    int64_t at_fire[MAX_P] = {0}; /* each player's fighting units at fire time */
    for (int k = 0; k < p->players; k++)
        at_fire[k] = w->region[r].units[k] - (peace ? peace[k] : 0);

    for (int s = 0; s < p->players; s++) {
        if (!count[s])
            continue;
        int loss;
        if (eff[s] <= second_eff) {
            loss = count[s];
        } else {
            int64_t l = (second_eff + mult[s] - 1) / mult[s];
            if (l >= count[s])
                l = count[s] - 1;
            loss = (int)l;
        }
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
    if (neutral > 0) {
        int nloss;
        if (neutral_eff <= second_eff) {
            nloss = neutral;
        } else {
            int64_t l = (second_eff + nmult - 1) / nmult;
            if (l >= neutral)
                l = neutral - 1;
            nloss = (int)l;
        }
        g->neutral_units = (uint16_t)(neutral - nloss);
    }

    /* R5.5 merit for the surviving player side (neutral garrison yields 0 merit;
     * a fight triggered by defection yields 0 merit as penalty). */
    if (survivor != NO_PLAYER) {
        n = side_players(w, r, survivor, p->players, order);
        int64_t s = count[survivor], merit = 0;
        if (defector_mask == 0) {
            for (int e_side = 0; e_side < p->players; e_side++) {
                if (e_side == survivor || !count[e_side])
                    continue;
                int64_t e = count[e_side];
                merit += e >= s ? (int64_t)p->merit_coeff * CENTI * e
                                : (int64_t)p->merit_coeff * CENTI * e * e / s;
            }
            merit *= mult_now(w, p);
        }
        if (merit > 0) {
            int64_t wgt[MAX_P], share[MAX_P];
            for (int i = 0; i < n; i++)
                wgt[i] = at_fire[order[i]] > 0 ? at_fire[order[i]] : 0;
            split(merit, n, order, wgt, s, NULL, share);
            for (int i = 0; i < n; i++)
                w->score[order[i]] += share[i];
        }
        emit(out, EV_FIGHT, r, survivor, NO_PLAYER, (int32_t)merit);
    } else {
        emit(out, EV_FIGHT, r, NO_PLAYER, NO_PLAYER, 0);
    }
    tidy_alliances(w, out);
}

/* R7.2 step 3: resolve all fights immediately (wave 1 excludes marching defectors; wave 2 settles any remaining clash). */
static void step_fights(World *w, const Map *m, const Params *p, Scratch *sc, Events *out)
{
    tidy_alliances(w, out);
    static const uint16_t zero_peace[MAX_P] = {0};
    for (int r = 0; r < m->n; r++) {
        Region *g = &w->region[r];
        merge_allies(w, r);
        for (int k = 0; k < p->players; k++) { /* R4.8: the two armies meet in battle here, so the request is off */
            int to = w->intent[k].leader;
            if (!w->ask_until[k] || to < 0 || !g->units[k])
                continue;
            for (int j = 0; j < p->players; j++) /* them or anyone in their camp */
                if (g->units[j] && (j == to || engine_allied(w, j, to)) &&
                    engine_side_of(w, r, k) != engine_side_of(w, r, j)) {
                    ask_end(w, k, out);
                    break;
                }
        }
        int count[MAX_P];
        int fighting = side_counts(w, r, p->players, sc->peace[r], count) + (g->neutral_units > 0 ? 1 : 0);
        if (sc->fight[r] && fighting >= 2)
            resolve_fight(w, m, p, r, sc->peace[r], sc->defector_mask[r], out);
        int only;
        int total_sides = sides_in(w, r, p->players, &only) + (g->neutral_units > 0 ? 1 : 0);
        if (total_sides >= 2)
            resolve_fight(w, m, p, r, zero_peace, sc->defector_mask[r], out);
    }
}

/* R7.2 step 4: instant capture (+intel card), per-castle spawn, territory points, elimination. */
static void step_economy(World *w, const Map *m, const Params *p, Events *out)
{
    /* 1. instant capture when a castle has 0 neutral garrison and 1 player side */
    for (int r = 0; r < m->n; r++) {
        Region *g = &w->region[r];
        int side;
        if (g->neutral_units > 0 || sides_in(w, r, p->players, &side) != 1)
            continue;
        bool owner_inside = g->owner != NO_PLAYER && (in_side(w, r, side, g->owner) || engine_allied(w, side, g->owner));
        if (owner_inside)
            continue;
        g->owner = (int8_t)side;
        int got_card = 0;
        if (w->hand_count[side] < p->hand_max) {
            w->hand_count[side]++;
            got_card = 1;
        }
        emit(out, EV_CAPTURE, r, side, NO_PLAYER, got_card);
    }

    /* 2. per-castle auto-spawn up to engine_unit_cap() when uncontested.
     * After HQ opening protection ends, a player down to their last castle spawns faster. */
    if (p->spawn_interval > 0) {
        int owned[MAX_P] = {0};
        for (int r = 0; r < m->n; r++) {
            int o = w->region[r].owner;
            if (o >= 0 && o < p->players)
                owned[o]++;
        }
        int fast = p->last_castle_mult > 1 ? p->spawn_interval / p->last_castle_mult : p->spawn_interval;
        if (fast < 1)
            fast = 1;
        bool boost_active = w->tick >= p->hq_protect_ticks;
        for (int r = 0; r < m->n; r++) {
            Region *g = &w->region[r];
            int o = g->owner;
            if (o < 0 || o >= p->players || g->neutral_units > 0)
                continue;
            int iv = (boost_active && owned[o] == 1) ? fast : p->spawn_interval;
            int smult = engine_spawn_mult(m, p, r); /* 重鎮 (R2.12) */
            if (smult > 1) {
                int civ = p->spawn_interval / smult;
                if (civ < 1)
                    civ = 1;
                if (civ < iv)
                    iv = civ;
            }
            if ((w->tick + 1) % iv != 0)
                continue;
            bool enemy_present = false;
            for (int k = 0; k < p->players; k++)
                if (k != o && g->units[k] > 0)
                    enemy_present = true;
            if (!enemy_present && g->units[o] < engine_unit_cap(m, p, r)) {
                g->units[o]++;
                emit(out, EV_REFILL, r, o, NO_PLAYER, 1);
            }
        }
    }

    /* 3. territory points, paid once per second (every TICKS_PER_SEC ticks) */
    if ((w->tick + 1) % TICKS_PER_SEC == 0) {
        int mult = mult_now(w, p);
        for (int r = 0; r < m->n; r++) {
            int o = w->region[r].owner;
            if (o != NO_PLAYER)
                w->score[o] += (int64_t)p->territory_centi * mult * engine_score_mult(m, p, r);
        }
    }

    /* 4. elimination check: 0 castles and 0 total units */
    for (int k = 0; k < p->players; k++) {
        if (w->eliminated[k])
            continue;
        int owned = 0;
        for (int r = 0; r < m->n; r++)
            if (w->region[r].owner == k)
                owned++;
        if (owned == 0 && engine_total_units(w, k) == 0) {
            w->eliminated[k] = true;
            if (w->line[k] >= 0) {
                w->line[w->line[k]] = -1;
                w->line[k] = -1;
            }
            emit(out, EV_ELIMINATED, -1, k, NO_PLAYER, 0);
        }
    }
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
    step_economy(w, m, p, out);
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
        fnv(&h, &g->neutral_units, sizeof g->neutral_units);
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
    fnv(&h, w->eliminated, sizeof w->eliminated);
    fnv(&h, w->exposed_until, sizeof w->exposed_until);
    fnv(&h, w->allow, sizeof w->allow);
    fnv(&h, w->line, sizeof w->line);
    for (int k = 0; k < MAX_P; k++) {
        fnv(&h, &w->intent[k].leader, sizeof w->intent[k].leader);
        fnv(&h, &w->intent[k].region, sizeof w->intent[k].region);
        fnv(&h, &w->ask_until[k], sizeof w->ask_until[k]);
    }
    /* The shared RNG state: any divergence that touched randomness shows up here
     * (OpenTTD uses its RNG state as the whole desync checksum). */
    fnv(&h, &w->rng.s, sizeof w->rng.s);
    return h;
}

int engine_route(const World *w, const Map *m, int player, int from, int dest, uint8_t *path, int max)
{
    if (!w || !m || from < 0 || from >= m->n || dest < 0 || dest >= m->n || from == dest)
        return 0;
    int prev[MAX_R], queue[MAX_R], head = 0, tail = 0;
    for (int r = 0; r < m->n; r++)
        prev[r] = -2;
    prev[from] = -1;
    queue[tail++] = from;
    while (head < tail && prev[dest] == -2) {
        int r = queue[head++];
        for (int i = 0; i < m->nadj[r]; i++) {
            int o = m->adj[r][i];
            if (prev[o] != -2 || (o != dest && w->region[o].owner != player))
                continue;
            prev[o] = r;
            queue[tail++] = o;
        }
    }
    if (prev[dest] == -2)
        return 0;
    int n = 0;
    for (int r = dest; r != from; r = prev[r])
        n++;
    if (n > max)
        return 0;
    int i = n;
    for (int r = dest; r != from; r = prev[r])
        path[--i] = (uint8_t)r;
    return n;
}

uint64_t engine_reach(const World *w, const Map *m, int player, int from)
{
    if (!w || !m || from < 0 || from >= m->n)
        return 0;
    uint64_t seen = 1ull << from, out = 0;
    int queue[MAX_R], head = 0, tail = 0;
    queue[tail++] = from;
    while (head < tail) {
        int r = queue[head++];
        for (int i = 0; i < m->nadj[r]; i++) {
            int o = m->adj[r][i];
            out |= 1ull << o;
            if (!(seen >> o & 1u) && w->region[o].owner == player) {
                seen |= 1ull << o;
                queue[tail++] = o;
            }
        }
    }
    return out & ~(1ull << from);
}

void make_view(const World *w, const Map *m, int player, View *out)
{
    memset(out, 0, sizeof *out);
    out->world = w;
    out->player = player;

    if (player >= 0 && player < m->players && w->eliminated[player]) {
        for (int r = 0; r < m->n; r++)
            out->visible[r] = true;
    } else {
        /* R6.1: regions with your or your allies' units or castles, plus their neighbours (allies share sight). */
        uint32_t camp = (player >= 0 && player < MAX_P ? w->allow[player] : 0) | (1u << player);
        for (int r = 0; r < m->n; r++) {
            bool seen = false;
            for (int k = 0; k < m->players && !seen; k++)
                seen = ((camp >> k) & 1) && (w->region[r].units[k] > 0 || w->region[r].owner == k);
            if (!seen)
                continue;
            out->visible[r] = true;
            for (int i = 0; i < m->nadj[r]; i++)
                out->visible[m->adj[r][i]] = true;
        }
    }

    /* 被盯上: alive score leader(s) OR players currently exposed after defecting */
    int64_t best = INT64_MIN;
    for (int k = 0; k < m->players; k++)
        if (!w->eliminated[k] && w->score[k] > best)
            best = w->score[k];
    for (int k = 0; k < m->players; k++) {
        bool top = !w->eliminated[k] && best != INT64_MIN && w->score[k] == best;
        bool exposed = w->tick < w->exposed_until[k];
        out->spotlit[k] = top || exposed;
    }
}
