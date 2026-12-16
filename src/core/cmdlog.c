/* cmdlog.c - a match's command history (see cmdlog.h) */
#include "cmdlog.h"

#include <stdlib.h>
#include <string.h>

enum { MARK_OFF = 1, MARK_ON = 2 };

typedef struct {
    uint8_t n;
    Cmd *cmd;          /* NULL when n == 0 */
} TickCmds;

struct CmdLog {
    int nplayers, cmd_delay;
    int32_t ticks;
    TickCmds *cmds;    /* [tick * MAX_P + player] */
    bool *have;        /* same index: a record exists */
    uint8_t *mark;     /* same index: MARK_OFF / MARK_ON */
};

CmdLog *cmdlog_new(int nplayers, int32_t ticks, int cmd_delay)
{
    if (nplayers < 1 || nplayers > MAX_P || ticks <= 0)
        return NULL;
    CmdLog *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->nplayers = nplayers;
    c->cmd_delay = cmd_delay;
    c->ticks = ticks;
    size_t n = (size_t)ticks * MAX_P;
    c->cmds = calloc(n, sizeof *c->cmds);
    c->have = calloc(n, sizeof *c->have);
    c->mark = calloc(n, sizeof *c->mark);
    if (!c->cmds || !c->have || !c->mark) {
        cmdlog_free(c);
        return NULL;
    }
    return c;
}

void cmdlog_free(CmdLog *c)
{
    if (!c)
        return;
    if (c->cmds)
        for (size_t i = 0; i < (size_t)c->ticks * MAX_P; i++)
            free(c->cmds[i].cmd);
    free(c->cmds);
    free(c->have);
    free(c->mark);
    free(c);
}

static bool in_range(const CmdLog *c, int32_t t, int player)
{
    return t >= 0 && t < c->ticks && player >= 0 && player < c->nplayers;
}

int cmdlog_set_cmds(CmdLog *c, int32_t t, int player, const Cmd *cmds, int n)
{
    if (!in_range(c, t, player) || n < 0 || n > MAX_CMDS)
        return 1;
    size_t i = (size_t)t * MAX_P + (size_t)player;
    if (c->have[i])
        return 0;
    if (n) {
        c->cmds[i].cmd = malloc((size_t)n * sizeof(Cmd));
        if (!c->cmds[i].cmd)
            return -1;
        memcpy(c->cmds[i].cmd, cmds, (size_t)n * sizeof(Cmd));
    }
    c->cmds[i].n = (uint8_t)n;
    c->have[i] = true;
    return 0;
}

static void set_mark(CmdLog *c, int player, int32_t t, uint8_t bit)
{
    if (in_range(c, t, player))
        c->mark[(size_t)t * MAX_P + (size_t)player] |= bit;
}

void cmdlog_set_offline(CmdLog *c, int player, int32_t t) { set_mark(c, player, t, MARK_OFF); }
void cmdlog_set_online(CmdLog *c, int player, int32_t t) { set_mark(c, player, t, MARK_ON); }

int cmdlog_add_record(CmdLog *c, uint32_t tick, uint8_t player, const uint8_t *payload, uint16_t len)
{
    if (player & (LOG_OFFLINE | LOG_ONLINE)) {
        int p = player & 0x3f;
        if (len != 0 || tick >= (uint32_t)c->ticks || p >= c->nplayers || (player & LOG_OFFLINE && player & LOG_ONLINE))
            return 1;
        set_mark(c, p, (int32_t)tick, player & LOG_OFFLINE ? MARK_OFF : MARK_ON);
        return 0;
    }
    uint32_t t;
    Cmd cmds[MAX_CMDS];
    uint8_t n;
    if (player >= c->nplayers || proto_decode_tick(payload, len, &t, cmds, &n, MAX_CMDS) < 0 || t != tick ||
        t >= (uint32_t)c->ticks)
        return 1; /* commands for after the end, or garbage: no client ever ran them */
    return cmdlog_set_cmds(c, (int32_t)t, player, cmds, n);
}

int cmdlog_input(const CmdLog *c, const World *w, int32_t t, TickInput *in)
{
    memset(in, 0, sizeof *in);
    int missing = -1;
    for (int p = 0; p < c->nplayers; p++) {
        uint8_t mk = t >= 0 && t < c->ticks ? c->mark[(size_t)t * MAX_P + (size_t)p] : 0;
        if (mk == (MARK_OFF | MARK_ON))
            mk = 0; /* gone and back on the same tick: nothing changes */
        in->went_offline[p] = mk & MARK_OFF;
        in->went_online[p] = mk & MARK_ON;
        bool counts = w->offline[p] ? in->went_online[p] : !in->went_offline[p];
        if (t < c->cmd_delay || !counts)
            continue; /* nobody sends for the first ticks (5.6); offline is empty (R7.4) */
        size_t i = (size_t)t * MAX_P + (size_t)p;
        if (t >= c->ticks || !c->have[i]) {
            if (missing < 0)
                missing = p;
            continue;
        }
        in->ncmd[p] = c->cmds[i].n;
        if (c->cmds[i].n)
            memcpy(in->cmd[p], c->cmds[i].cmd, c->cmds[i].n * sizeof(Cmd));
    }
    return missing;
}

bool cmdlog_was_offline(const CmdLog *c, int player)
{
    for (int32_t t = 0; t < c->ticks; t++)
        if (cmdlog_mark(c, player, t, false))
            return true;
    return false;
}

bool cmdlog_mark(const CmdLog *c, int player, int32_t t, bool online)
{
    return in_range(c, t, player) && (c->mark[(size_t)t * MAX_P + (size_t)player] & (online ? MARK_ON : MARK_OFF));
}

int cmdlog_reveal_dest(const CmdLog *c, const World *w, const Map *m, const March *mv)
{
    if (!c || !w || !m || !mv || !mv->used || mv->follow >= 0)
        return -1;
    (void)m; /* the legal destinations were fixed in mv->reach when it left (R3.2) */
    int32_t t = mv->arrive_tick;
    int player = mv->player;
    if (t < c->cmd_delay || !in_range(c, t, player))
        return -1;
    bool off = w->offline[player];
    for (int32_t k = w->tick; k <= t; k++) {
        if (!in_range(c, k, player))
            continue;
        uint8_t mk = c->mark[(size_t)k * MAX_P + (size_t)player];
        if (mk == (MARK_OFF | MARK_ON))
            mk = 0;
        off = off ? !(mk & MARK_ON) : (bool)(mk & MARK_OFF);
    }
    if (off)
        return -1;
    size_t idx = (size_t)t * MAX_P + (size_t)player;
    if (!c->have[idx])
        return -1;
    const TickCmds *tc = &c->cmds[idx];
    for (int i = 0; i < tc->n; i++) {
        const Cmd *cmd = &tc->cmd[i];
        if (cmd->op == CMD_REVEAL && cmd->u.reveal.depart_id == mv->depart_id) {
            if (cmd->u.reveal.dest >= MAX_R || !(mv->reach >> cmd->u.reveal.dest & 1u))
                return -1;
            uint8_t h[COMMIT_LEN];
            engine_commit(cmd->u.reveal.dest, cmd->u.reveal.nonce, mv->depart_id, h);
            return memcmp(h, mv->commit, COMMIT_LEN) == 0 ? cmd->u.reveal.dest : -1;
        }
    }
    return -1;
}
