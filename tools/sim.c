/* sim.c - zh-sim: balance simulator. Plays many matches of bots straight through the rules engine,
 * with no network and no clock, and prints how each seat (HQ position) and each kind of score did.
 *
 *   build/zh-sim -n 6 -g 300                     # 300 matches on the default map for 6 players
 *   build/zh-sim -m maps/grid7.txt -n 6 --standard
 *
 * Bots decide with the same bot_decide() as the real client (src/core/bot_brain.c). Commands take
 * effect on the tick they are decided (no 〔指令延遲〕) and intel cards are not dealt (they need the
 * server); neither changes who wins where, which is what this is for.
 */
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bot_brain.h"
#include "mission.h"
#include "engine.h"
#include "params.h"
#include "playback.h"

typedef struct {
    bool used;
    uint16_t id;
    uint8_t from, dest;
    uint8_t nonce[NONCE_LEN];
    int32_t at;              /* tick the reveal must run on (the arrival) */
} Pending;

typedef struct {
    int me;
    int32_t tick;
    TickInput *in;
    Rng *rng;
    const Params *p;
    uint16_t next_id;
    Pending pend[MAX_MARCH];
} Seat;

static void put(Seat *s, const Cmd *c)
{
    int k = s->me;
    if (s->in->ncmd[k] < MAX_CMDS)
        s->in->cmd[k][s->in->ncmd[k]++] = *c;
}

static void io_cmd(void *ctx, const Cmd *c) { put(ctx, c); }

static bool io_move(void *ctx, int from, int count, int dest)
{
    Seat *s = ctx;
    int slot = -1;
    for (int i = 0; i < MAX_MARCH && slot < 0; i++)
        if (!s->pend[i].used)
            slot = i;
    if (slot < 0 || s->in->ncmd[s->me] >= MAX_CMDS)
        return false;
    Pending *pd = &s->pend[slot];
    pd->used = true;
    pd->id = s->next_id++;
    pd->from = (uint8_t)from;
    pd->dest = (uint8_t)dest;
    pd->at = s->tick + s->p->march_ticks;
    for (int i = 0; i < NONCE_LEN; i++)
        pd->nonce[i] = (uint8_t)rng_next(s->rng);
    Cmd c;
    memset(&c, 0, sizeof c);
    c.op = CMD_DEPART;
    c.u.depart.from = (uint8_t)from;
    c.u.depart.count = (uint16_t)count;
    c.u.depart.depart_id = pd->id;
    engine_commit((uint8_t)dest, pd->nonce, pd->id, c.u.depart.commit);
    put(s, &c);
    return true;
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [-m map] [-n players] [-g games] [-s first_seed] [-t ticks] [--standard] [--merit N] [-v]\n"
            "  default map: maps/std<n>.txt (maps/short<n>.txt without --standard), else maps/grid7.txt\n",
            argv0);
}

int main(int argc, char **argv)
{
    const char *map_path = NULL;
    int n = 6, games = 200, ticks = 0, verbose = 0;
    bool standard = false;
    uint64_t seed0 = 1;
    int merit_coeff = -1;
    static struct option opts[] = {{"standard", no_argument, NULL, 'S'}, {"merit", required_argument, NULL, 'M'},
                                   {"help", no_argument, NULL, 'h'}, {0, 0, 0, 0}};
    int ch;
    while ((ch = getopt_long(argc, argv, "m:n:g:s:t:vh", opts, NULL)) != -1) {
        switch (ch) {
        case 'm': map_path = optarg; break;
        case 'n': n = atoi(optarg); break;
        case 'g': games = atoi(optarg); break;
        case 's': seed0 = strtoull(optarg, NULL, 10); break;
        case 't': ticks = atoi(optarg); break;
        case 'S': standard = true; break;
        case 'v': verbose = 1; break;
        case 'M': merit_coeff = atoi(optarg); break;
        default: usage(argv[0]); return ch == 'h' ? 0 : 1;
        }
    }
    if (n < 2 || n > MAX_P || games < 1) {
        usage(argv[0]);
        return 1;
    }
    char path[256], err[128];
    if (!map_path) {
        snprintf(path, sizeof path, "maps/%s%d.txt", standard ? "std" : "short", n);
        FILE *f = fopen(path, "r");
        if (!f)
            snprintf(path, sizeof path, "maps/std%d.txt", n), f = fopen(path, "r");
        if (!f)
            snprintf(path, sizeof path, "maps/grid7.txt");
        else
            fclose(f);
        map_path = path;
    }
    static Map m;
    if (map_load_grid(&m, map_path, n, err, sizeof err) < 0) {
        fprintf(stderr, "%s\n", err);
        return 1;
    }
    Params p;
    if (standard)
        params_standard(&p, n);
    else
        params_short(&p, n);
    if (ticks)
        p.match_ticks = ticks;
    if (merit_coeff >= 0)
        p.merit_coeff = merit_coeff; /* try another 〔戰功係數〕 */

    double idwins[MAX_P] = {0};
    static Map base;
    base = m;
    Rng shuffle;
    rng_seed(&shuffle, seed0 ^ 0x5EA75EA7ULL);
    double score[MAX_P] = {0}, wins[MAX_P] = {0}, rank[MAX_P] = {0}, merit[MAX_P] = {0}, units[MAX_P] = {0};
    double fights = 0, captures = 0, objects = 0, joins = 0, defects = 0, merit_all = 0, score_all = 0;
    double m_dealt[MISSION_KINDS] = {0}, m_done[MISSION_KINDS] = {0}, m_flips = 0;
    Rng mrng;
    rng_seed(&mrng, seed0 ^ 0x3155104EULL);
    static World w;
    static TickInput in;
    static Seat seat[MAX_P];
    static UiStats st;
    Events ev;
    for (int g = 0; g < games; g++) {
        uint64_t seed = seed0 + (uint64_t)g * 0x9E3779B97F4A7C15ULL;
        /* Seat players at HQs in a random order each game, so the table below measures positions
         * (index = HQ digit - 1) and player-id effects (R7.3 ties) show up separately. */
        int seat_of[MAX_P];
        for (int k = 0; k < n; k++)
            seat_of[k] = k;
        for (int k = n - 1; k > 0; k--) {
            int j = (int)rng_below(&shuffle, (uint32_t)k + 1), x = seat_of[k];
            seat_of[k] = seat_of[j];
            seat_of[j] = x;
        }
        m = base;
        for (int k = 0; k < n; k++) {
            m.hq[k] = base.hq[seat_of[k]];
            m.hq_of[m.hq[k]] = (int8_t)k;
        }
        engine_init(&w, &m, &p, seed);
        ui_stats_reset(&st);
        Rng rng[MAX_P];
        for (int k = 0; k < n; k++) {
            rng_seed(&rng[k], seed ^ (0xA5A5A5A5ULL * (uint64_t)(k + 1)));
            memset(&seat[k], 0, sizeof seat[k]);
            seat[k].me = k;
            seat[k].in = &in;
            seat[k].rng = &rng[k];
            seat[k].p = &p;
        }
        for (int32_t t = 0; t < p.match_ticks; t++) {
            memset(&in, 0, sizeof in);
            for (int k = 0; k < n; k++) {
                Seat *s = &seat[k];
                s->tick = t;
                for (int i = 0; i < MAX_MARCH; i++) { /* reveals due now (R3.5) */
                    Pending *pd = &s->pend[i];
                    if (!pd->used || pd->at > t)
                        continue;
                    if (pd->at == t && in.ncmd[k] < MAX_CMDS) {
                        Cmd c;
                        memset(&c, 0, sizeof c);
                        c.op = CMD_REVEAL;
                        c.u.reveal.depart_id = pd->id;
                        c.u.reveal.dest = pd->dest;
                        memcpy(c.u.reveal.nonce, pd->nonce, NONCE_LEN);
                        put(s, &c);
                    }
                    pd->used = false;
                }
                BotView v = {&w, &m, &p, n, k, NULL, 0, &rng[k]};
                BotIO io = {s, io_cmd, io_move, NULL, NULL};
                bot_decide(&v, &io);
            }
            engine_step(&w, &m, &p, &in, &ev);
            ui_stats_feed(&st, &w, &ev, n);
        }
        int order[MAX_P];
        for (int k = 0; k < n; k++)
            order[k] = k;
        for (int i = 0; i < n; i++)
            for (int j = i + 1; j < n; j++)
                if (w.score[order[j]] > w.score[order[i]]) {
                    int x = order[i];
                    order[i] = order[j];
                    order[j] = x;
                }
        int top = 0;
        for (int k = 0; k < n; k++)
            top += w.score[k] == w.score[order[0]];
        for (int i = 0; i < n; i++) {
            int k = order[i];
            rank[seat_of[k]] += i + 1;
            if (w.score[k] == w.score[order[0]]) {
                wins[seat_of[k]] += 1.0 / top;
                idwins[k] += 1.0 / top;
            }
        }
        for (int k = 0; k < n; k++) {
            score[seat_of[k]] += w.score[k] / 100.0;
            merit[seat_of[k]] += st.merit[k] / 100.0;
            units[seat_of[k]] += engine_total_units(&w, k);
            captures += st.captures[k];
            objects += st.objects[k];
            joins += st.joins[k];
            defects += st.defects[k];
            merit_all += st.merit[k] / 100.0;
            score_all += w.score[k] / 100.0;
        }
        fights += st.fights;
        /* secret missions (R1.6): the bots do not pursue them, so this is the chance rate; and how often
         * the bonus changes who wins */
        Mission ms[MAX_P];
        mission_deal(&mrng, &m, n, ms);
        int64_t fin[MAX_P];
        int best = 0;
        for (int k = 0; k < n; k++) {
            bool done = mission_done(&w, &m, n, k, &ms[k]);
            m_dealt[ms[k].kind]++;
            m_done[ms[k].kind] += done;
            fin[k] = w.score[k] + (done ? p.mission_centi : 0);
            if (fin[k] > fin[best])
                best = k;
        }
        m_flips += fin[best] > w.score[order[0]] && best != order[0] && w.score[best] != w.score[order[0]];
        if (verbose)
            printf("game %d: winner %c with %.2f\n", g, 'A' + order[0], w.score[order[0]] / 100.0);
    }

    printf("map %s, %d players, %s preset, %d ticks, %d games\n", map_path, n, standard ? "standard" : "short",
           p.match_ticks, games);
    m = base;
    printf("seat  hq   win%%   rank  score   merit  units   (seat = HQ digit; players are seated at random)\n");
    double wmin = 1e9, wmax = 0;
    for (int k = 0; k < n; k++) {
        char rn[8];
        bot_region_name(&m, m.hq[k], rn);
        double wr = 100.0 * wins[k] / games;
        wmin = wr < wmin ? wr : wmin;
        wmax = wr > wmax ? wr : wmax;
        printf("  %c   %-4s %5.1f  %5.2f  %6.1f  %6.1f  %5.1f\n", 'A' + k, rn, wr, rank[k] / games, score[k] / games,
               merit[k] / games, units[k] / games);
    }
    printf("win%% spread %.1f (fair share %.1f); by player id:", wmax - wmin, 100.0 / n);
    for (int k = 0; k < n; k++)
        printf(" %c %.1f", 'A' + k, 100.0 * idwins[k] / games);
    printf("\n");
    printf("per match: fights %.1f, captures %.1f, objects %.1f, joins %.1f, defects %.1f; merit is %.0f%% of all points\n",
           fights / games, captures / games, objects / games, joins / games, defects / games,
           score_all > 0 ? 100.0 * merit_all / score_all : 0);
    static const char *mk[MISSION_KINDS] = {"", "hold", "ahead", "wide", "ally"};
    printf("missions (bonus %d, not pursued by bots): done", p.mission_centi / CENTI);
    for (int k = 1; k < MISSION_KINDS; k++)
        printf(" %s %.0f%%", mk[k], m_dealt[k] ? 100.0 * m_done[k] / m_dealt[k] : 0);
    printf("; bonus changes the winner in %.0f%% of matches\n", 100.0 * m_flips / games);
    return 0;
}
