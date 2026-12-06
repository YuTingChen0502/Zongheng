/* mission.c - secret missions (see mission.h) */
#include <stdio.h>

#include "mission.h"

static int territories(const Map *m)
{
    int t = 0;
    for (int r = 0; r < m->n; r++)
        t += m->type[r] == REGION_NEUTRAL || m->type[r] == REGION_HQ;
    return t;
}

/* WIDE: a fair share of the territories plus one, so it takes some taking. */
static int wide_target(const Map *m, int n)
{
    return (territories(m) + n - 1) / n + 1;
}

void mission_deal(Rng *rng, const Map *m, int n, Mission out[MAX_P])
{
    int neutral[MAX_R], nn = 0;
    for (int r = 0; r < m->n; r++)
        if (m->type[r] == REGION_NEUTRAL)
            neutral[nn++] = r;
    for (int k = 0; k < MAX_P; k++) {
        out[k].kind = MISSION_NONE;
        out[k].arg = 0;
        if (k >= n)
            continue;
        for (;;) {
            int kind = 1 + (int)rng_below(rng, MISSION_KINDS - 1);
            if (kind == MISSION_HOLD && nn > 0) {
                out[k].arg = (uint8_t)neutral[rng_below(rng, (uint32_t)nn)];
            } else if (kind == MISSION_AHEAD && n > 1) {
                int t = (int)rng_below(rng, (uint32_t)(n - 1));
                out[k].arg = (uint8_t)(t >= k ? t + 1 : t); /* anyone but ourselves */
            } else if (kind == MISSION_WIDE) {
                out[k].arg = (uint8_t)wide_target(m, n);
            } else if (kind == MISSION_ALLY && n > 1) {
                out[k].arg = 0;
            } else {
                continue; /* not possible on this map or with this many players: roll again */
            }
            out[k].kind = (uint8_t)kind;
            break;
        }
    }
}

bool mission_valid(const Map *m, int n, int player, const Mission *ms)
{
    switch (ms->kind) {
    case MISSION_HOLD: return ms->arg < m->n && m->type[ms->arg] == REGION_NEUTRAL;
    case MISSION_AHEAD: return ms->arg < n && ms->arg != player;
    case MISSION_WIDE: return ms->arg >= 1 && ms->arg <= MAX_R;
    case MISSION_ALLY: return ms->arg == 0;
    default: return false;
    }
}

int mission_owned(const World *w, const Map *m, int k)
{
    int c = 0;
    for (int r = 0; r < m->n; r++)
        c += (m->type[r] == REGION_NEUTRAL || m->type[r] == REGION_HQ) && w->region[r].owner == k;
    return c;
}

static bool in_alliance(const World *w, int k)
{
    for (int i = 0; i < MAX_P; i++) {
        const Alliance *a = &w->alliance[i];
        if (!a->used)
            continue;
        if (a->leader == k && a->nmembers > 0)
            return true;
        for (int j = 0; j < a->nmembers; j++)
            if (a->members[j] == k)
                return true;
    }
    return false;
}

bool mission_done(const World *w, const Map *m, int n, int player, const Mission *ms)
{
    if (player < 0 || player >= n || !mission_valid(m, n, player, ms))
        return false;
    switch (ms->kind) {
    case MISSION_HOLD: return w->region[ms->arg].owner == player;
    case MISSION_AHEAD: return w->score[player] > w->score[ms->arg];
    case MISSION_WIDE: return mission_owned(w, m, player) >= ms->arg;
    case MISSION_ALLY: return in_alliance(w, player);
    default: return false;
    }
}

void mission_text(const Map *m, const Mission *ms, char *out, size_t cap)
{
    switch (ms->kind) {
    case MISSION_HOLD:
        snprintf(out, cap, "結束時佔有 %c%d", 'a' + ms->arg % m->w, ms->arg / m->w + 1);
        break;
    case MISSION_AHEAD: snprintf(out, cap, "結束時積分贏過 %c", 'A' + ms->arg); break;
    case MISSION_WIDE: snprintf(out, cap, "結束時擁有 %d 塊以上地盤", ms->arg); break;
    case MISSION_ALLY: snprintf(out, cap, "結束時身在聯手之中"); break;
    default: snprintf(out, cap, "無"); break;
    }
}
