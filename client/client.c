/* client.c - the 縱橫 player program (design doc 5.2, 5.6, 5.10, 5.11)
 *
 * Every player program runs the whole game. Each tick it sends its commands
 * for tick t + 〔指令延遲〕 to every other player (and a copy to the server),
 * waits until it holds every online player's commands for tick t, then runs
 * engine_step(). Nobody referees; identical inputs give identical worlds.
 *
 * Threads (5.11):
 *   - network thread (main): select() over the server, every peer, and the
 *     listening socket; complete messages update shared state
 *   - tick thread: paces ticks, sends our commands, waits, advances the world
 *   - UI: the interface (ncurses or the raylib window) runs on the main thread
 *     and the network loop moves to its own thread; it reads snapshots (ui.h)
 * Shared state is protected by G.mx; each socket also has its own send lock.
 *
 * State machine (5.10): CONNECTING -> WAIT_SETUP -> MESHING -> READY -> RUNNING -> ENDED.
 *
 * Disconnect (5.7): when we wait on a peer longer than 〔停頓回報〕 we tell the server.
 * The server decides the drop. On its command query we freeze that peer (no more of its
 * commands are accepted) and report every tick of its commands we hold; the offline
 * announcement then fills our gaps and names the first offline tick, which every
 * client feeds to the engine as TickInput.went_offline (R7.4).
 *
 * Rejoin (P1): run the program again with the same name. The server sends a welcome, the
 * setup and the whole command log; we run it through our own engine (CmdLog) and say when
 * we have caught up. The server then announces the tick we are back from; peers re-mesh with
 * us and wait for our commands again from that tick (TickInput.went_online).
 * Not yet: re-meshing after a failed mesh, backup relay (P1), cards.
 */
#include <errno.h>
#include <getopt.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "buf.h"
#include "cmdlog.h"
#include "engine.h"
#include "frame.h"
#include "net.h"
#include "params.h"
#include "playback.h"
#include "proto.h"
#include "ui.h"

#define WINDOW 64            /* ticks of commands we can buffer ahead */
#define HEARTBEAT_MS 1000
#define PEER_CONNECT_MS 1000 /* give up on a peer address well inside the server's 3 s heartbeat timeout */
#define END_WAIT_MS 3000
#define SERVER MAX_P         /* index of the server in send_mx[] */

typedef enum { C_CONNECTING, C_WAIT_SETUP, C_MESHING, C_READY, C_RUNNING, C_ENDED } CState;
static const char *cstate_name[] = {"CONNECTING", "WAIT_SETUP", "MESHING", "READY", "RUNNING", "ENDED"};

typedef struct {
    int fd;
    int id;                  /* -1 until HELLO arrives */
    FrameReader *rd;
} Pending;

static struct {
    pthread_mutex_t mx;
    pthread_cond_t cv;
    CState state;

    /* options */
    bool quiet, bot;
    bool autoplay;           /* --autoplay: the bot plays while the interface watches (demos, tests) */
    char name[NAME_LEN + 1];
    char server_host[64];
    uint16_t server_port;

    /* sockets */
    int server_fd;
    FrameReader *server_rd;
    bool server_alive;
    int listen_fd;
    uint16_t listen_port;
    int peer_fd[MAX_P];
    FrameReader *peer_rd[MAX_P];
    Pending pending[MAX_P];
    pthread_mutex_t send_mx[MAX_P + 1];

    /* game */
    SetupMsg setup;
    int me, n;
    Map map;
    Params params;
    World world;

    /* command buffer, indexed by tick % WINDOW */
    int32_t slot_tick[WINDOW];
    bool have[WINDOW][MAX_P];
    Cmd cmds[WINDOW][MAX_P][MAX_CMDS];
    uint8_t ncmd[WINDOW][MAX_P];

    int32_t cur_tick;        /* next tick to compute */

    /* outgoing commands: the UI and the bot push here, the tick thread drains (one queue for all inputs) */
    Cmd queue[MAX_CMDS];
    int nqueue;
    uint16_t next_depart_id;
    Rng local_rng;           /* private randomness (nonces, bot choices); never the shared World.rng */
    struct {
        bool used;
        uint16_t id;
        uint8_t dest;
        uint8_t nonce[NONCE_LEN];
        int32_t reveal_tick; /* -1 until the departure is scheduled */
        uint8_t from;
        bool delivered;      /* destination already handed to the server for a watch (5.5) */
    } reveal[MAX_MARCH];
    int64_t start_at;        /* local monotonic time of tick 0 */
    pthread_t tick_th;
    bool tick_started, tick_done, end_received, quit;
    int64_t done_at;
    int stat_fights, stat_joins, stat_defects, stat_lines; /* events seen, for the itest summary */

    /* disconnect handling (5.7) */
    int32_t offline_from[MAX_P]; /* first offline tick per player (R7.4), INT32_MAX while online */
    int32_t online_from[MAX_P];  /* tick a player came (or comes) back on, INT32_MAX if never */
    bool frozen[MAX_P];          /* under command query or offline: its tick commands are no longer accepted */
    int32_t test_drop_at;        /* test hook: vanish at this tick after a partial send, -1 = off */

    /* rejoin (P1): we are coming back into a running match */
    bool rejoining;
    int32_t rejoin_at;           /* ticks before this come from the server's log; INT32_MAX until announced */
    int32_t catchup_to;          /* say we are caught up once we computed this tick (welcome) */
    bool ready_sent;
    CmdLog *hist;                /* the server's command log, for the ticks before rejoin_at */

    /* intel cards (R6.6, 5.5) */
    uint8_t hand[8];         /* kinds the server told us, oldest first */
    int nhand;
    uint8_t card_q[MAX_CMDS][3]; /* kind, a, b for each CMD_CARD in the queue, in order */
    int ncard_q;
    struct { uint64_t regions; int32_t from, until; } notice[16]; /* someone watches these: deliver */
    struct { uint64_t regions; int32_t until; } mywatch[4];       /* our own watches */
    struct { int8_t a, b; int32_t until; } mytap[4];              /* lines we listen to */
    int32_t copy_until[MAX_P]; /* our line with this player is tapped: copy it to the server until then */
    int stat_cards, stat_intel; /* cards used; watch results and tapped lines received */

    /* interface */
    bool ui;
    int waiting_on;
    bool desync;
    pthread_mutex_t log_mx;  /* own lock: say() is called with and without G.mx held */
    char log[UI_LOG_LINES][UI_LOG_LEN];
    int tone[UI_LOG_LINES];
    int nlog;
    int64_t line_last;       /* last message on our secret line, for the idle hang-up (R6.4) */
    int line_seen;           /* who we were on a line with, to notice a new call */

    /* graphical interface (ui.h additions) */
    UiEvent ring[UI_EV_RING];  /* every tick's events, for animation and sound */
    uint32_t ev_seq;
    UiStats stats;
    Playback *rec;           /* every TickInput we ran, so the player can watch the match again */
    bool rec_failed;         /* out of memory while recording: no replay */
    bool replay_mode;        /* ui_snapshot shows the recording instead of the live world */
    bool login;              /* no --name given: the window asks for it first */
    bool connecting, net_started;
    char conn_error[128];
    pthread_t net_th;
    bool net_th_live;        /* net_th was started and not joined yet */
} G = {.mx = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .log_mx = PTHREAD_MUTEX_INITIALIZER,
       .waiting_on = -1, .line_seen = -1, .test_drop_at = -1};

_Static_assert(WINDOW <= MAX_HELD, "an inventory must fit every tick we can hold");

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void log_line(int tone, const char *text)
{
    pthread_mutex_lock(&G.log_mx);
    if (G.nlog == UI_LOG_LINES) {
        memmove(G.log[0], G.log[1], sizeof G.log[0] * (UI_LOG_LINES - 1));
        memmove(G.tone, G.tone + 1, sizeof G.tone[0] * (UI_LOG_LINES - 1));
        G.nlog--;
    }
    snprintf(G.log[G.nlog], UI_LOG_LEN, "%s", text);
    G.tone[G.nlog++] = tone;
    pthread_mutex_unlock(&G.log_mx);
}

static void say(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n > (int)sizeof line - 2)
        n = (int)sizeof line - 2;
    if (G.ui) { /* the terminal belongs to ncurses: show it in the log panel instead */
        log_line(TONE_NET, line);
        return;
    }
    /* one write per line so several programs sharing a terminal don't interleave mid-line */
    char out[600];
    int m = snprintf(out, sizeof out, "[%s] %s\n", G.name, line);
    if (write(STDERR_FILENO, out, (size_t)(m < (int)sizeof out ? m : (int)sizeof out - 1)) < 0)
        return;
}

static void set_state(CState s)
{
    if (!G.quiet && !G.ui)
        say("state %s -> %s", cstate_name[G.state], cstate_name[s]);
    G.state = s;
}

static void anomaly(const char *from, uint8_t type)
{
    say("anomaly: msg 0x%02x from %s in state %s, ignored", type, from, cstate_name[G.state]);
}

/* Send to a peer (0..MAX_P-1) or SERVER under that socket's own lock. The fd is read
 * under the lock so a concurrent close can't hand us a stale descriptor.
 * Send failures surface as EOF on the read side, which the network thread handles. */
static void send_dest(int dest, uint8_t type, const void *p, uint16_t len)
{
    pthread_mutex_lock(&G.send_mx[dest]);
    int fd = dest == SERVER ? G.server_fd : G.peer_fd[dest];
    if (fd >= 0)
        frame_send(fd, type, p, len);
    pthread_mutex_unlock(&G.send_mx[dest]);
}

static void send_server(uint8_t type, const void *p, uint16_t len)
{
    send_dest(SERVER, type, p, len);
}

/* ---------- command buffer ---------- */

/* Store one player's commands for a tick. Caller holds G.mx. Returns 0, 1 for a duplicate (the
 * sender is the same, so is the content; resent after a rejoin), -1 if out of window. */
static int store_cmds(int player, uint32_t tick, const Cmd *cmds, uint8_t n)
{
    if ((int64_t)tick < G.cur_tick || (int64_t)tick >= (int64_t)G.cur_tick + WINDOW)
        return -1;
    int slot = (int)(tick % WINDOW);
    if (G.slot_tick[slot] != (int32_t)tick) {
        G.slot_tick[slot] = (int32_t)tick;
        memset(G.have[slot], 0, sizeof G.have[slot]);
    }
    if (G.have[slot][player])
        return 1;
    memcpy(G.cmds[slot][player], cmds, n * sizeof *cmds);
    G.ncmd[slot][player] = n;
    G.have[slot][player] = true;
    pthread_cond_broadcast(&G.cv);
    return 0;
}

/* Do player p's commands count in tick t, the next tick to compute? Offline from offline_from
 * (R7.4), back from online_from (rejoin), judged on the world at the start of t. Caller holds G.mx. */
static bool counts(int p, int32_t t)
{
    return G.world.offline[p] ? t == G.online_from[p] : t < G.offline_from[p];
}

/* Lowest player we are still waiting on for tick t, or -1 if we have everything. Caller holds G.mx. */
static int missing_for(int32_t t)
{
    if (t < G.params.cmd_delay)
        return -1; /* nobody could have sent commands for the first ticks (5.6 step 5) */
    int slot = (int)(t % WINDOW);
    for (int p = 0; p < G.n; p++) {
        if (!counts(p, t))
            continue;
        if (G.slot_tick[slot] != t || !G.have[slot][p])
            return p;
    }
    return -1;
}

/* ---------- tick thread ---------- */

/* Queue a move (R3.2). Only the starting region and count go out now; the destination is
 * hidden behind SHA-256(dest || nonce || id) until the arrival tick (R3.5, 5.5). Caller holds G.mx. */
static bool queue_move(int from, int count, int dest)
{
    int slot = -1;
    for (int i = 0; i < MAX_MARCH && slot < 0; i++)
        if (!G.reveal[i].used)
            slot = i;
    if (slot < 0 || G.nqueue >= MAX_CMDS - 4)
        return false;
    uint16_t id = G.next_depart_id++;
    G.reveal[slot].used = true;
    G.reveal[slot].id = id;
    G.reveal[slot].dest = (uint8_t)dest;
    G.reveal[slot].reveal_tick = -1;
    G.reveal[slot].from = (uint8_t)from;
    G.reveal[slot].delivered = false;
    for (int i = 0; i < NONCE_LEN; i += 8) {
        uint64_t r = rng_next(&G.local_rng);
        memcpy(G.reveal[slot].nonce + i, &r, NONCE_LEN - i < 8 ? (size_t)(NONCE_LEN - i) : 8);
    }
    Cmd *c = &G.queue[G.nqueue++];
    memset(c, 0, sizeof *c);
    c->op = CMD_DEPART;
    c->u.depart.from = (uint8_t)from;
    c->u.depart.count = (uint16_t)count;
    c->u.depart.depart_id = id;
    engine_commit((uint8_t)dest, G.reveal[slot].nonce, id, c->u.depart.commit);
    return true;
}

/* ---------- bot ---------- */

static bool queue_card(int kind, int a, int b);
static void region_name(int r, char out[8]);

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
static int strongest_other(int r, int me, int *size)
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

static void queue_cmd(const Cmd *c) /* caller holds G.mx */
{
    if (G.nqueue < MAX_CMDS - 4)
        G.queue[G.nqueue++] = *c;
}

static void queue_join(int leader, int region) /* caller holds G.mx */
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
static void bot_think(void)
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

static void region_name(int r, char out[8])
{
    snprintf(out, 8, "%c%d", 'a' + r % G.map.w, r / G.map.w + 1);
}

/* Turn this tick's events into log lines, keeping only what this player may know (R6.2).
 * `before` and `after` are the views at the start and end of the tick: a fight we lost
 * our units in still happened in sight. Caller holds G.mx. */
static void log_events(const Events *ev, const View *before, const View *after)
{
    char line[UI_LOG_LEN], rn[8];
    for (int i = 0; i < ev->n; i++) {
        const Event *e = &ev->ev[i];
        bool seen = e->region >= 0 && (before->visible[e->region] || after->visible[e->region]);
        char who = e->a >= 0 ? (char)('A' + e->a) : '?';
        if (e->region >= 0)
            region_name(e->region, rn);
        int tone = TONE_PLAIN;
        line[0] = '\0';
        switch (e->type) {
        case EV_FIGHT:
            if (!seen)
                break;
            tone = TONE_BAD;
            if (e->a >= 0)
                snprintf(line, sizeof line, "交火 %s：%c 勝，戰功 +%d.%02d", rn, who, e->value / CENTI, e->value % CENTI);
            else
                snprintf(line, sizeof line, "交火 %s：同歸於盡", rn);
            break;
        case EV_STANDOFF:
            if (seen)
                snprintf(line, sizeof line, "%s 對峙中", rn);
            break;
        case EV_CAPTURE: /* territory ownership is public */
            tone = e->a == G.me ? TONE_GOOD : TONE_PLAIN;
            snprintf(line, sizeof line, "%c 佔領地盤 %s", who, rn);
            break;
        case EV_ALERT:
            if (e->a == G.me) {
                tone = TONE_ALERT;
                snprintf(line, sizeof line, "告急！你的地盤 %s 正被佔領", rn);
            }
            break;
        case EV_OBJECT_SPAWN:
            snprintf(line, sizeof line, "%s 出現%s", rn, e->value == OBJ_RECRUIT ? "人手" : "檔案");
            break;
        case EV_OBJECT_TAKEN: /* that it was taken is public; by whom is not */
            if (e->a == G.me) {
                tone = TONE_GOOD;
                snprintf(line, sizeof line, e->value == OBJ_RECRUIT ? "你在 %s 招到人手" : "你在 %s 拿到檔案", rn);
            } else {
                snprintf(line, sizeof line, "%s 的%s被取走", rn, e->value == OBJ_RECRUIT ? "人手" : "檔案");
            }
            break;
        case EV_REFILL:
            if (e->a == G.me)
                snprintf(line, sizeof line, "補人 +1（%s）", rn);
            break;
        case EV_ENDGAME:
            tone = TONE_BAD;
            snprintf(line, sizeof line, "收網開始！得分加倍");
            break;
        case EV_DEPART:
            if (seen && e->a != G.me)
                snprintf(line, sizeof line, "%c 從 %s 出發 %d 人，目的地不明", who, rn, e->value);
            break;
        case EV_ARRIVE:
            if (seen && e->a != G.me)
                snprintf(line, sizeof line, "%c 抵達 %s（%d 人）", who, rn, e->value);
            break;
        case EV_JOIN:
            if (!seen && e->a != G.me && e->b != G.me)
                break;
            tone = e->a == G.me || e->b == G.me ? TONE_GOOD : TONE_PLAIN;
            if (e->value)
                snprintf(line, sizeof line, "%c 加入 %c 的聯手（%s）", who, 'A' + e->b, rn);
            else
                snprintf(line, sizeof line, "%c 不讓 %c 加入聯手（%s）", 'A' + e->b, who, rn);
            break;
        case EV_DEFECT:
            if (!seen && e->a != G.me && e->b != G.me)
                break;
            tone = TONE_BAD;
            snprintf(line, sizeof line, "%c 倒戈！在 %s 離開聯手", who, rn);
            break;
        case EV_LEADER:
            if (seen)
                snprintf(line, sizeof line, "%s 的聯手改由 %c 帶頭", rn, who);
            break;
        case EV_LINE_OPEN: /* who talks to whom is public (R6.2) */
            tone = e->a == G.me || e->b == G.me ? TONE_LINE : TONE_PLAIN;
            snprintf(line, sizeof line, "%c 與 %c 開始通密線", who, 'A' + e->b);
            break;
        case EV_LINE_BUSY:
            if (e->a == G.me)
                snprintf(line, sizeof line, "%c 忙線中", 'A' + e->b);
            break;
        case EV_LINE_CLOSE:
            tone = e->a == G.me || e->b == G.me ? TONE_LINE : TONE_PLAIN;
            snprintf(line, sizeof line, "%c 掛斷與 %c 的密線", who, 'A' + e->b);
            break;
        case EV_CARD_USED: /* R6.2: public, kind hidden */
            snprintf(line, sizeof line, "%c 用了一張情報卡", who);
            break;
        case EV_REVEAL_FAIL:
            if (e->a == G.me) {
                tone = TONE_ALERT;
                snprintf(line, sizeof line, "揭曉失敗，人馬退回 %s", rn);
            }
            break;
        default:
            break;
        }
        if (line[0])
            log_line(tone, line);
    }
}

/* R6.4: hang up after 〔閒置時間〕 without a word. Done by sending the ordinary hang-up
 * command, so every client sees the line close on the same tick. Tick thread. */
static void line_idle_check(void)
{
    pthread_mutex_lock(&G.mx);
    int peer = G.world.line[G.me];
    int64_t now = now_ms();
    if (peer != G.line_seen) {
        G.line_seen = peer;
        G.line_last = now; /* a new call starts the idle clock */
    }
    if (peer >= 0 && now - G.line_last > (int64_t)G.params.idle_ticks * TICK_MS) {
        Cmd c;
        memset(&c, 0, sizeof c);
        c.op = CMD_LINE;
        c.u.line.open = 0;
        c.u.line.peer = (uint8_t)peer;
        queue_cmd(&c);
        G.line_last = now;
    }
    pthread_mutex_unlock(&G.mx);
}

/* Take everything queued for execution tick `exec`: reveals due at `exec`, then new orders. */
/* ---------- intel cards (R6.6, 5.5) ---------- */

static const char *card_name(int kind) { return kind == CARD_WATCH ? "監視" : kind == CARD_TAP ? "監聽" : "?"; }

static void send_intel(uint8_t type, const IntelMsg *m)
{
    uint8_t buf[64];
    int len = proto_encode_intel(buf, sizeof buf, type, m);
    if (len > 0)
        send_server(type, buf, (uint16_t)len);
}

/* Queue a card use: CMD_CARD goes in the tick (kind hidden), the kind and target go to the
 * server privately once we know the tick it executes on. Caller holds G.mx. */
static bool queue_card(int kind, int a, int b)
{
    int at = -1;
    for (int i = 0; i < G.nhand && at < 0; i++)
        if (G.hand[i] == kind)
            at = i;
    if (at < 0 || G.state != C_RUNNING || G.nqueue >= MAX_CMDS - 4 || G.ncard_q >= G.world.hand_count[G.me])
        return false;
    memmove(&G.hand[at], &G.hand[at + 1], (size_t)(G.nhand - at - 1));
    G.nhand--;
    Cmd *c = &G.queue[G.nqueue++];
    memset(c, 0, sizeof *c);
    c->op = CMD_CARD;
    G.card_q[G.ncard_q][0] = (uint8_t)kind;
    G.card_q[G.ncard_q][1] = (uint8_t)a;
    G.card_q[G.ncard_q][2] = (uint8_t)b;
    G.ncard_q++;
    return true;
}

/* The first queued card use leaves in the tick that executes at `exec`. Caller holds G.mx. */
static void card_sent(int32_t exec)
{
    IntelMsg m;
    memset(&m, 0, sizeof m);
    m.kind = G.card_q[0][0];
    m.a = G.card_q[0][1];
    m.b = G.card_q[0][2];
    m.tick = (uint32_t)exec;
    send_intel(MSG_CARD_USE, &m);
    if (m.kind == CARD_WATCH) { /* R6.6: we see the region and its neighbours ourselves */
        uint64_t regions = 1ULL << m.a;
        for (int i = 0; i < G.map.nadj[m.a]; i++)
            regions |= 1ULL << G.map.adj[m.a][i];
        int slot = 0;
        for (int i = 0; i < 4; i++)
            if (G.mywatch[i].until < G.mywatch[slot].until)
                slot = i;
        G.mywatch[slot].regions = regions;
        G.mywatch[slot].until = exec + G.params.watch_ticks;
    }
    G.stat_cards++;
    memmove(G.card_q[0], G.card_q[1], sizeof G.card_q[0] * (size_t)(G.ncard_q - 1));
    G.ncard_q--;
}

/* Regions our own watches show at tick t (R6.6). */
static uint64_t watched_at(int32_t t)
{
    uint64_t r = 0;
    for (int i = 0; i < 4; i++)
        if (G.mywatch[i].until > t)
            r |= G.mywatch[i].regions;
    return r;
}

static void apply_watch(View *v, int32_t t)
{
    uint64_t r = watched_at(t);
    for (int i = 0; i < G.map.n; i++)
        if (r >> i & 1)
            v->visible[i] = true;
}

/* After tick t: claim files we picked up, and hand the server the destination of any of our
 * marches that left a watched region during its window and is still on the way (5.5). */
static void intel_after_step(int32_t t, const Events *ev)
{
    for (int i = 0; i < ev->n; i++)
        if (ev->ev[i].type == EV_OBJECT_TAKEN && ev->ev[i].a == G.me && ev->ev[i].value == OBJ_FILE) {
            IntelMsg m;
            memset(&m, 0, sizeof m);
            m.tick = (uint32_t)t;
            m.a = (uint8_t)ev->ev[i].region;
            send_intel(MSG_FILE_TAKEN, &m);
        }
    for (int i = 0; i < MAX_MARCH; i++) {
        if (!G.reveal[i].used || G.reveal[i].reveal_tick < 0 || G.reveal[i].delivered)
            continue;
        int32_t left = G.reveal[i].reveal_tick - G.params.march_ticks;
        if (left > t)
            continue;
        for (int j = 0; j < 16; j++)
            if (G.notice[j].until > left && G.notice[j].from <= left && (G.notice[j].regions >> G.reveal[i].from & 1)) {
                IntelMsg m;
                memset(&m, 0, sizeof m);
                m.id = G.reveal[i].id;
                m.dest = G.reveal[i].dest;
                memcpy(m.nonce, G.reveal[i].nonce, NONCE_LEN);
                send_intel(MSG_DEST_DELIVER, &m);
                G.reveal[i].delivered = true;
                break;
            }
    }
}

static void region_name(int r, char out[8]);

/* Server messages about cards. Caller holds G.mx. */
static void on_intel(uint8_t type, const uint8_t *p, uint16_t len)
{
    char line[UI_LOG_LEN], rn[8], rd[8];
    if (G.state != C_RUNNING) {
        anomaly("server", type);
        return;
    }
    if (type == MSG_TAP_CONTENT) {
        uint8_t a, b;
        char text[LINE_TEXT_MAX + 1];
        if (proto_decode_tap_text(p, len, &a, &b, text, sizeof text) < 0 || a >= G.n || b >= G.n)
            return;
        snprintf(line, sizeof line, "[監聽] %c→%c：%s", 'A' + a, 'A' + b, text);
        log_line(TONE_LINE, line);
        G.stat_intel++;
        return;
    }
    IntelMsg m;
    if (proto_decode_intel(p, len, type, &m) < 0) {
        anomaly("server", type);
        return;
    }
    switch (type) {
    case MSG_CARD_KIND:
        if (G.nhand < 8)
            G.hand[G.nhand++] = m.kind;
        snprintf(line, sizeof line, "拿到情報卡：%s", card_name(m.kind));
        log_line(TONE_GOOD, line);
        break;
    case MSG_WATCH_NOTICE: {
        int slot = 0;
        for (int i = 0; i < 16; i++)
            if (G.notice[i].until < G.notice[slot].until)
                slot = i;
        G.notice[slot].regions = m.regions;
        G.notice[slot].from = (int32_t)m.tick;
        G.notice[slot].until = (int32_t)m.until;
        break;
    }
    case MSG_WATCH_RESULT:
        if (m.a >= G.n || m.b >= G.map.n || m.dest >= G.map.n)
            return;
        region_name(m.b, rn);
        region_name(m.dest, rd);
        snprintf(line, sizeof line, "[監視] %c 的 %d 人從 %s 出發，目的地 %s", 'A' + m.a, m.count, rn, rd);
        log_line(TONE_ALERT, line);
        G.stat_intel++;
        break;
    case MSG_TAP_BEGIN:
        if (m.a >= G.n || m.b >= G.n)
            return;
        if (m.role == 1) {
            int slot = 0;
            for (int i = 0; i < 4; i++)
                if (G.mytap[i].until < G.mytap[slot].until)
                    slot = i;
            G.mytap[slot].a = (int8_t)m.a;
            G.mytap[slot].b = (int8_t)m.b;
            G.mytap[slot].until = (int32_t)m.until;
            snprintf(line, sizeof line, "開始監聽 %c 和 %c 的密線", 'A' + m.a, 'A' + m.b);
            log_line(TONE_LINE, line);
        } else if (m.a == G.me || m.b == G.me) { /* quietly copy our lines; nothing on screen (5.5) */
            G.copy_until[m.a == G.me ? m.b : m.a] = (int32_t)m.until;
        }
        break;
    case MSG_NOISE:
        if (m.a < G.n) {
            snprintf(line, sizeof line, "與 %c 的線路有雜音……", 'A' + m.a);
            log_line(TONE_ALERT, line);
        }
        break;
    }
}

static uint8_t drain_commands(int32_t exec, Cmd *out)
{
    uint8_t n = 0;
    pthread_mutex_lock(&G.mx);
    for (int i = 0; i < MAX_MARCH && n < MAX_CMDS; i++) {
        if (!G.reveal[i].used || G.reveal[i].reveal_tick != exec)
            continue;
        Cmd *c = &out[n++];
        memset(c, 0, sizeof *c);
        c->op = CMD_REVEAL;
        c->u.reveal.depart_id = G.reveal[i].id;
        c->u.reveal.dest = G.reveal[i].dest;
        memcpy(c->u.reveal.nonce, G.reveal[i].nonce, NONCE_LEN);
        G.reveal[i].used = false;
    }
    for (int q = 0; q < G.nqueue && n < MAX_CMDS; q++) {
        out[n] = G.queue[q];
        if (out[n].op == CMD_DEPART) /* departs at exec, arrives (and must reveal) march_ticks later */
            for (int i = 0; i < MAX_MARCH; i++)
                if (G.reveal[i].used && G.reveal[i].reveal_tick < 0 && G.reveal[i].id == out[n].u.depart.depart_id)
                    G.reveal[i].reveal_tick = exec + G.params.march_ticks;
        if (out[n].op == CMD_CARD && G.ncard_q > 0)
            card_sent(exec);
        n++;
    }
    G.nqueue = 0;
    G.ncard_q = 0;
    pthread_mutex_unlock(&G.mx);
    return n;
}

static void *tick_main(void *arg)
{
    (void)arg;
    static TickInput in;
    Events ev;
    uint8_t buf[1024];
    const int delay = G.params.cmd_delay;
    const int32_t end = G.params.match_ticks;
    uint64_t fp = 0;

    for (int32_t t = 0; t < end; t++) {
        sleep_ms(G.start_at + (int64_t)t * TICK_MS - now_ms());
        pthread_mutex_lock(&G.mx);
        int32_t back = G.rejoin_at; /* 0 unless we are rejoining */
        pthread_mutex_unlock(&G.mx);

        /* 1. our commands for t + delay: keep, send to every peer, copy to the server
         *    (a returning player has nothing to say before the tick it is back on) */
        if (t + delay < end && t + delay >= back) {
            Cmd mine[MAX_CMDS];
            if (G.bot || G.autoplay)
                bot_think();
            line_idle_check();
            uint8_t nm = drain_commands(t + delay, mine);
            int len = proto_encode_tick(buf, sizeof buf, (uint32_t)(t + delay), mine, nm);
            pthread_mutex_lock(&G.mx);
            store_cmds(G.me, (uint32_t)(t + delay), mine, nm);
            pthread_mutex_unlock(&G.mx);
            if (t == G.test_drop_at) {
                /* Test hook for 5.7's partial delivery: this tick reaches only the even-numbered
                 * peers and never the server, then we vanish without a goodbye. */
                for (int p = 0; p < G.n; p += 2)
                    if (p != G.me)
                        send_dest(p, MSG_TICK_CMDS, buf, (uint16_t)len);
                say("test: dropping out at tick %d after a partial send", t);
                _exit(3);
            }
            for (int p = 0; p < G.n; p++)
                if (p != G.me)
                    send_dest(p, MSG_TICK_CMDS, buf, (uint16_t)len);
            send_server(MSG_CMD_COPY, buf, (uint16_t)len);
        }

        /* 2. wait for everyone's tick-t commands; before our return they come from the server's log */
        pthread_mutex_lock(&G.mx);
        bool from_log = t < G.rejoin_at;
        while (from_log && !G.quit && cmdlog_input(G.hist, &G.world, t, &in) >= 0) {
            struct timeval tv;
            gettimeofday(&tv, NULL);
            struct timespec ts = {tv.tv_sec + 1, (long)tv.tv_usec * 1000};
            pthread_cond_timedwait(&G.cv, &G.mx, &ts);
        }
        int64_t wait_from = now_ms();
        bool stall_said = false;
        int who;
        while (!from_log && (who = missing_for(t)) >= 0 && !G.quit) {
            G.waiting_on = now_ms() - wait_from > TICK_MS ? who : -1;
            struct timeval tv;
            gettimeofday(&tv, NULL);
            struct timespec ts = {tv.tv_sec, (long)tv.tv_usec * 1000 + 50 * 1000000L};
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&G.cv, &G.mx, &ts);
            if (!stall_said && now_ms() - wait_from > G.params.stall_report_ms) {
                say("tick %d: waiting for player %d (%s), reporting a stall", t, who, G.setup.name[who]);
                uint8_t sb[8];
                int sl = proto_encode_stall(sb, sizeof sb, (uint8_t)who, (uint32_t)t);
                send_server(MSG_STALL_REPORT, sb, (uint16_t)sl); /* 5.7 step 1 */
                stall_said = true;
            }
        }
        if (G.quit) {
            pthread_mutex_unlock(&G.mx);
            break;
        }

        /* 3. advance the world */
        if (!from_log) { /* from the log, cmdlog_input has built `in` already */
            memset(&in, 0, sizeof in);
            for (int p = 0; p < G.n; p++) {
                if (t >= delay && counts(p, t)) { /* R7.4: empty while offline */
                    int slot = (int)(t % WINDOW);
                    in.ncmd[p] = G.ncmd[slot][p];
                    memcpy(in.cmd[p], G.cmds[slot][p], in.ncmd[p] * sizeof(Cmd));
                }
                in.went_offline[p] = t == G.offline_from[p]; /* the same tick on every client */
                in.went_online[p] = t == G.online_from[p];
            }
        }
        G.waiting_on = -1;
        View before, after;
        make_view(&G.world, &G.map, G.me, &before);
        apply_watch(&before, t);
        if (G.rec && !G.rec_failed && pb_record(G.rec, t, &in) < 0)
            G.rec_failed = true;
        engine_step(&G.world, &G.map, &G.params, &in, &ev);
        for (int p = 0; p < G.n; p++)
            if (in.went_online[p] && G.offline_from[p] < t)
                G.offline_from[p] = INT32_MAX; /* back now: its old drop is spent; a new one gets a new tick */
        ui_ring_push(G.ring, &G.ev_seq, &ev, t);
        ui_stats_feed(&G.stats, &G.world, &ev, G.n);
        make_view(&G.world, &G.map, G.me, &after);
        apply_watch(&after, t);
        if (t >= G.catchup_to) /* not the whole history while catching up */
            log_events(&ev, &before, &after);
        if (!from_log)
            intel_after_step(t, &ev);
        G.cur_tick = t + 1;
        if (G.rejoining && !G.ready_sent && G.cur_tick >= G.catchup_to) {
            send_server(MSG_REJOIN_READY, NULL, 0);
            G.ready_sent = true;
            say("caught up at tick %d; waiting for the server to schedule our return", G.cur_tick);
        }
        fp = world_fingerprint(&G.world);
        int64_t my_score = G.world.score[G.me];
        int my_units = engine_total_units(&G.world, G.me);
        int fights = 0;
        for (int i = 0; i < ev.n; i++) {
            fights += ev.ev[i].type == EV_FIGHT;
            G.stat_joins += ev.ev[i].type == EV_JOIN;
            G.stat_defects += ev.ev[i].type == EV_DEFECT;
            G.stat_lines += ev.ev[i].type == EV_LINE_OPEN;
        }
        G.stat_fights += fights;
        pthread_mutex_unlock(&G.mx);

        if (!from_log && (t + 1) % G.params.reconcile_ticks == 0) { /* 5.8 */
            int len = proto_encode_tick_fp(buf, sizeof buf, (uint32_t)(t + 1), fp);
            send_server(MSG_FINGERPRINT, buf, (uint16_t)len);
        }
        if (!G.quiet && !G.ui && (t + 1) % TICKS_PER_SEC == 0)
            say("tick %d/%d | fp %016llx | score %lld.%02lld | units %d", t + 1, end, (unsigned long long)fp,
                (long long)(my_score / CENTI), (long long)(my_score % CENTI), my_units);
    }

    int len = proto_encode_tick_fp(buf, sizeof buf, (uint32_t)G.cur_tick, fp);
    send_server(MSG_RESULT, buf, (uint16_t)len);
    pthread_mutex_lock(&G.mx);
    say("finished at tick %d, fingerprint %016llx, score %lld.%02lld, fights %d joins %d defects %d lines %d cards %d intel %d", G.cur_tick,
        (unsigned long long)fp, (long long)(G.world.score[G.me] / CENTI), (long long)(G.world.score[G.me] % CENTI),
        G.stat_fights, G.stat_joins, G.stat_defects, G.stat_lines, G.stat_cards, G.stat_intel);
    set_state(C_ENDED);
    G.tick_done = true;
    G.done_at = now_ms();
    pthread_mutex_unlock(&G.mx);
    return NULL;
}

/* ---------- network thread: message handling (5.10, player table) ---------- */

static bool mesh_complete(void)
{
    for (int p = 0; p < G.n; p++)
        if (p != G.me && G.peer_fd[p] < 0)
            return false;
    return true;
}

static void check_mesh(void)
{
    if (G.state == C_MESHING && mesh_complete()) {
        send_server(MSG_MESH_DONE, NULL, 0);
        set_state(C_READY);
    }
}

/* A peer link came up mid-match (a rejoin): send our stored commands again for every tick the
 * other side may still need, from max(next tick, the tick the returning player is back on).
 * Duplicates are harmless; the receiver keeps the first copy. Caller holds G.mx. */
static void resend_own(int p)
{
    int32_t from = G.cur_tick;
    if (G.online_from[p] != INT32_MAX && G.online_from[p] > from)
        from = G.online_from[p];
    if (G.rejoin_at > from)
        from = G.rejoin_at;
    uint8_t buf[1024];
    for (int s = 0; s < WINDOW; s++) {
        if (G.slot_tick[s] < from || !G.have[s][G.me])
            continue;
        int len = proto_encode_tick(buf, sizeof buf, (uint32_t)G.slot_tick[s], G.cmds[s][G.me], G.ncmd[s][G.me]);
        if (len > 0)
            send_dest(p, MSG_TICK_CMDS, buf, (uint16_t)len);
    }
}

/* 5.6 step 4: the lower id dials the higher id. Caller holds G.mx. */
static void dial_peer(int j)
{
    uint8_t hello = (uint8_t)G.me;
    int fd = net_connect_ipv4(G.setup.ip[j], G.setup.port[j], PEER_CONNECT_MS);
    if (fd < 0) {
        say("cannot connect to player %d: %s", j, strerror(errno));
        return; /* TODO: report to the server so it can re-mesh */
    }
    G.peer_rd[j] = malloc(sizeof(FrameReader));
    frame_reader_init(G.peer_rd[j]);
    frame_send(fd, MSG_HELLO, &hello, 1);
    pthread_mutex_lock(&G.send_mx[j]);
    G.peer_fd[j] = fd;
    pthread_mutex_unlock(&G.send_mx[j]);
    if (G.state == C_RUNNING)
        resend_own(j);
}

/* Move pending connections whose HELLO we have (and can now validate) into the peer table. */
static void promote_pending(void)
{
    if (G.state < C_MESHING)
        return; /* 5.10: HELLO before setup is held until we know our own id */
    for (int i = 0; i < MAX_P; i++) {
        Pending *pd = &G.pending[i];
        if (pd->fd < 0 || pd->id < 0)
            continue;
        if (pd->id >= G.n || pd->id >= G.me || G.peer_fd[pd->id] >= 0) {
            say("bad hello id %d, closing", pd->id);
            close(pd->fd);
            free(pd->rd);
        } else {
            pthread_mutex_lock(&G.send_mx[pd->id]);
            G.peer_fd[pd->id] = pd->fd;
            pthread_mutex_unlock(&G.send_mx[pd->id]);
            G.peer_rd[pd->id] = pd->rd;
            if (!G.quiet)
                say("peer %d connected to us", pd->id);
            if (G.state == C_RUNNING)
                resend_own(pd->id); /* a rejoin: it may have missed some of our ticks */
        }
        pd->fd = -1;
        pd->rd = NULL;
    }
    check_mesh();
}

static void on_setup(const uint8_t *p, uint16_t len)
{
    char err[128];
    if (G.state != C_WAIT_SETUP) {
        anomaly("server", MSG_GAME_SETUP); /* TODO: re-mesh after a mesh timeout (5.6 step 7) */
        return;
    }
    if (proto_decode_setup(p, len, &G.setup) < 0 ||
        map_parse_grid(&G.map, G.setup.map_text, G.setup.nplayers, err, sizeof err) < 0) {
        say("bad game setup from server");
        G.quit = true;
        return;
    }
    G.me = G.setup.you;
    G.n = G.setup.nplayers;
    if (G.setup.preset == PRESET_STANDARD)
        params_standard(&G.params, G.n);
    else
        params_short(&G.params, G.n);
    if (G.setup.match_ticks)
        G.params.match_ticks = (int)G.setup.match_ticks;
    engine_init(&G.world, &G.map, &G.params, G.setup.seed);
    ui_stats_reset(&G.stats);
    if (G.ui && !G.rec) {
        G.rec = pb_new(&G.map, &G.params, G.setup.seed, G.n);
        G.rec_failed = !G.rec;
        for (int k = 0; G.rec && k < G.n; k++)
            pb_set_name(G.rec, k, G.setup.name[k]);
    }
    for (int t = 0; t < WINDOW; t++)
        G.slot_tick[t] = -1;
    for (int k = 0; k < MAX_P; k++)
        G.offline_from[k] = G.online_from[k] = INT32_MAX;
    if (!G.quiet && !G.ui)
        say("I am player %d of %d, seed %016llx", G.me, G.n, (unsigned long long)G.setup.seed);
    if (G.rejoining) {
        /* Straight into the match: the tick thread runs the log as fast as it arrives, then keeps
         * pace. No dialing yet; peers learn our new address from the announcement. */
        G.hist = cmdlog_new(G.n, G.params.match_ticks, G.params.cmd_delay);
        if (!G.hist) {
            say("out of memory for the command log");
            G.quit = true;
            return;
        }
        G.start_at = now_ms() - (int64_t)G.catchup_to * TICK_MS;
        set_state(C_RUNNING);
        if (pthread_create(&G.tick_th, NULL, tick_main, NULL) == 0)
            G.tick_started = true;
        return;
    }
    set_state(C_MESHING);

    for (int j = G.me + 1; j < G.n; j++)
        dial_peer(j);
    promote_pending();
    check_mesh();
}

static void close_peer(int p, const char *why);

/* 5.7 step 3: the server asks which of player x's commands we hold. From now on we accept
 * none of x's commands, so what we report is final: we can never compute a tick with a
 * command the server does not know about. Caller holds G.mx. */
static void on_cmd_query(const uint8_t *p, uint16_t len)
{
    if (G.state != C_RUNNING || len != 1 || p[0] >= G.n || p[0] == G.me) {
        if (G.state != C_ENDED) /* 5.10: after the match a query is ignored */
            anomaly("server", MSG_CMD_QUERY);
        return;
    }
    int x = p[0];
    G.frozen[x] = true;
    if (G.peer_fd[x] >= 0)
        close_peer(x, "dropped by the server");
    static CmdBatch b;
    static uint8_t buf[FRAME_MAX_PAYLOAD];
    memset(&b, 0, sizeof b);
    b.peer = (uint8_t)x;
    for (int s = 0; s < WINDOW; s++) {
        if (G.slot_tick[s] < 0 || !G.have[s][x])
            continue;
        b.rec[b.n].tick = (uint32_t)G.slot_tick[s];
        b.rec[b.n].ncmd = G.ncmd[s][x];
        memcpy(b.rec[b.n].cmd, G.cmds[s][x], G.ncmd[s][x] * sizeof(Cmd));
        b.n++;
    }
    int n = proto_encode_inventory(buf, sizeof buf, &b);
    if (n < 0) {
        say("cannot encode command inventory for player %d", x);
        return;
    }
    send_server(MSG_CMD_INVENTORY, buf, (uint16_t)n);
    if (!G.quiet)
        say("server asked about player %d; we hold %u tick(s) of its commands", x, (unsigned)b.n);
}

/* 5.7 step 4: fill in what we missed, then treat x as offline from the announced tick. Caller holds G.mx. */
static void on_offline(const uint8_t *p, uint16_t len)
{
    static CmdBatch b;
    if (G.state != C_RUNNING || proto_decode_offline(p, len, &b) < 0 || b.peer >= G.n) {
        if (G.state != C_ENDED)
            anomaly("server", MSG_OFFLINE);
        return;
    }
    int x = b.peer;
    if (x == G.me) {
        say("the server has declared us offline; leaving the match");
        G.quit = true;
        pthread_cond_broadcast(&G.cv);
        return;
    }
    int filled = 0;
    for (int i = 0; i < b.n; i++)
        if (b.rec[i].tick < b.from_tick && store_cmds(x, b.rec[i].tick, b.rec[i].cmd, b.rec[i].ncmd) == 0)
            filled++;
    G.frozen[x] = true;
    if (G.peer_fd[x] >= 0)
        close_peer(x, "offline");
    if ((int64_t)b.from_tick < G.cur_tick)
        say("BUG: player %d offline from tick %u but we already computed tick %d", x, b.from_tick, G.cur_tick - 1);
    int32_t from = b.from_tick > (uint32_t)INT32_MAX ? INT32_MAX : (int32_t)b.from_tick;
    if (G.online_from[x] != INT32_MAX && from <= G.online_from[x]) {
        /* lost again before the tick it was coming back on: it never returns (the log has both marks) */
        G.online_from[x] = INT32_MAX;
        say("%s 回來前又斷線，維持離線", G.setup.name[x]);
        pthread_cond_broadcast(&G.cv);
        return;
    }
    G.offline_from[x] = from;
    int32_t check = G.cur_tick > G.params.cmd_delay ? G.cur_tick : G.params.cmd_delay;
    if (check < G.rejoin_at) /* we rejoined: earlier ticks came from the server's log */
        check = G.rejoin_at;
    if (G.online_from[x] != INT32_MAX && check < G.online_from[x]) /* x sends nothing before its return */
        check = G.online_from[x];
    for (int32_t t = check; t < G.offline_from[x]; t++) {
        int s = (int)(t % WINDOW);
        if (G.slot_tick[s] != t || !G.have[s][x])
            say("BUG: still missing player %d's commands for tick %d after the announcement", x, t);
    }
    say("%s 斷線，從第 %d 拍起離線：指令視為空白，人馬原地不動，行軍中的退回出發區域（補了 %d 拍指令）",
        G.setup.name[x], G.offline_from[x], filled);
    pthread_cond_broadcast(&G.cv);
}

/* Rejoin (P1): the welcome (from_tick 0, only to us, before the setup) or the announcement
 * that player x is back from from_tick (x may be us). Caller holds G.mx. */
static void on_rejoin(const uint8_t *p, uint16_t len)
{
    RejoinMsg m;
    if (proto_decode_rejoin(p, len, &m) < 0) {
        anomaly("server", MSG_REJOIN);
        return;
    }
    if (m.from_tick == 0) {
        if (G.state != C_WAIT_SETUP) {
            anomaly("server", MSG_REJOIN);
            return;
        }
        G.rejoining = true;
        G.rejoin_at = INT32_MAX;
        G.catchup_to = m.now_tick > (uint32_t)INT32_MAX ? INT32_MAX : (int32_t)m.now_tick;
        say("rejoining a running match: catching up to tick %d from the server's log", G.catchup_to);
        return;
    }
    if (G.state != C_RUNNING || m.peer >= G.n || m.from_tick > (uint32_t)INT32_MAX) {
        anomaly("server", MSG_REJOIN);
        return;
    }
    int x = m.peer;
    int32_t back = (int32_t)m.from_tick;
    if (back < G.cur_tick)
        say("BUG: player %d is back from tick %d but we already computed tick %d", x, back, G.cur_tick - 1);
    G.setup.ip[x] = m.ip;
    G.setup.port[x] = m.port;
    G.online_from[x] = back;
    if (x == G.me) {
        G.rejoin_at = back;
        say("back in the match from tick %d", back);
        for (int j = G.me + 1; j < G.n; j++) /* the lower id dials; skip seats nobody will answer */
            if (G.peer_fd[j] < 0 && (!G.world.offline[j] || G.online_from[j] != INT32_MAX))
                dial_peer(j);
    } else {
        G.frozen[x] = false;
        say("%s 回到對局，從第 %d 拍起重新參與", G.setup.name[x], back);
        if (G.peer_fd[x] >= 0)
            resend_own(x);
        else if (G.me < x && G.rejoin_at != INT32_MAX) /* still catching up: we dial on our own return */
            dial_peer(x);
    }
    pthread_cond_broadcast(&G.cv);
}

/* MSG_CMD_LOG: records of the server's command log while we catch up. Caller holds G.mx. */
static void on_cmd_log(const uint8_t *p, uint16_t len)
{
    if (G.state != C_RUNNING || !G.hist) {
        anomaly("server", MSG_CMD_LOG);
        return;
    }
    for (size_t off = 0; off < len;) {
        uint32_t tick;
        uint8_t player;
        const uint8_t *payload;
        uint16_t plen;
        int used = proto_decode_log_rec(p + off, len - off, &tick, &player, &payload, &plen);
        if (used < 0) {
            say("malformed command log from the server");
            break;
        }
        if (cmdlog_add_record(G.hist, tick, player, payload, plen) < 0) {
            say("out of memory for the command log");
            G.quit = true;
            break;
        }
        /* Another player's return announced before we connected reaches us only as this marker:
         * remember it as the announcement would have, so we dial it on our own return. */
        int k = player & 0x3f;
        if (plen == 0 && k < G.n && k != G.me && tick <= (uint32_t)INT32_MAX) {
            if ((player & (LOG_ONLINE | LOG_OFFLINE)) == LOG_ONLINE)
                G.online_from[k] = (int32_t)tick;
            else if ((player & (LOG_ONLINE | LOG_OFFLINE)) == LOG_OFFLINE && G.online_from[k] != INT32_MAX &&
                     (int32_t)tick <= G.online_from[k])
                G.online_from[k] = INT32_MAX; /* lost again before it was back */
        }
        off += (size_t)used;
    }
    pthread_cond_broadcast(&G.cv);
}

static void on_server_message(uint8_t type, const uint8_t *p, uint16_t len)
{
    switch (type) {
    case MSG_REJOIN:
        on_rejoin(p, len);
        return;
    case MSG_CMD_LOG:
        on_cmd_log(p, len);
        return;
    case MSG_GAME_SETUP:
        on_setup(p, len);
        return;
    case MSG_START:
        if (G.state != C_READY || len != 2) {
            anomaly("server", type);
            return;
        }
        G.start_at = now_ms() + ((p[0] << 8) | p[1]);
        set_state(C_RUNNING);
        if (pthread_create(&G.tick_th, NULL, tick_main, NULL) == 0)
            G.tick_started = true;
        return;
    case MSG_DESYNC:
        G.desync = true;
        if (len == 4)
            say("server reports DESYNC at tick %u", (unsigned)((p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]));
        return;
    case MSG_END:
        say("match over; server says fingerprints %s", len == 1 && p[0] ? "agree" : "DISAGREE");
        G.end_received = true;
        return;
    case MSG_CMD_QUERY:
        on_cmd_query(p, len);
        return;
    case MSG_OFFLINE:
        on_offline(p, len);
        return;
    case MSG_HEARTBEAT:
        return;
    case MSG_CARD_KIND:
    case MSG_WATCH_NOTICE:
    case MSG_WATCH_RESULT:
    case MSG_TAP_BEGIN:
    case MSG_TAP_CONTENT:
    case MSG_NOISE:
        on_intel(type, p, len);
        return;
    default:
        anomaly("server", type);
    }
}

static void on_peer_message(int from, uint8_t type, const uint8_t *p, uint16_t len)
{
    switch (type) {
    case MSG_TICK_CMDS: {
        uint32_t tick;
        Cmd cmds[MAX_CMDS];
        uint8_t n;
        if (G.state != C_READY && G.state != C_RUNNING) {
            anomaly("peer", type);
            return;
        }
        if (G.frozen[from])
            return; /* 5.7: after the query only the server's announcement counts */
        if (proto_decode_tick(p, len, &tick, cmds, &n, MAX_CMDS) < 0 || store_cmds(from, tick, cmds, n) < 0)
            say("dropping bad tick commands from player %d", from); /* 5.10: out-of-range tick is an anomaly */
        return;
    }
    case MSG_LINE: { /* 5.10: shown only while we are on a line with the sender, else dropped */
        char text[LINE_TEXT_MAX + 1], shown[UI_LOG_LEN];
        if (G.state != C_RUNNING || G.world.line[G.me] != from || proto_decode_line(p, len, text, sizeof text) < 0)
            return;
        snprintf(shown, sizeof shown, "[密線] %c %s：%s", 'A' + from, G.setup.name[from], text);
        log_line(TONE_LINE, shown);
        G.line_last = now_ms();
        return;
    }
    default:
        anomaly("peer", type);
    }
}

/* Read from one socket; returns false if it closed. */
static bool pump(int fd, FrameReader *rd, void (*handle)(int, uint8_t, const uint8_t *, uint16_t), int who)
{
    ssize_t n = frame_reader_fill(rd, fd);
    if (n <= 0)
        return false;
    uint8_t type;
    const uint8_t *payload;
    uint16_t len;
    while (frame_reader_next(rd, &type, &payload, &len)) {
        pthread_mutex_lock(&G.mx);
        handle(who, type, payload, len);
        pthread_mutex_unlock(&G.mx);
    }
    return true;
}

static void server_handler(int who, uint8_t type, const uint8_t *p, uint16_t len)
{
    (void)who;
    on_server_message(type, p, len);
}

static void pending_handler(int i, uint8_t type, const uint8_t *p, uint16_t len)
{
    if (type != MSG_HELLO || len != 1 || G.pending[i].id >= 0) {
        anomaly("unidentified peer", type);
        return;
    }
    G.pending[i].id = p[0];
    promote_pending();
}

static void on_accept(void)
{
    int fd = accept(G.listen_fd, NULL, NULL);
    if (fd < 0)
        return;
    net_set_nodelay(fd);
    for (int i = 0; i < MAX_P; i++) {
        if (G.pending[i].fd < 0) {
            G.pending[i].fd = fd;
            G.pending[i].id = -1;
            G.pending[i].rd = malloc(sizeof(FrameReader));
            frame_reader_init(G.pending[i].rd);
            return;
        }
    }
    close(fd);
}

static void close_peer(int p, const char *why)
{
    if (G.state != C_ENDED) /* after the match everyone hangs up; that is not news */
        say("lost peer %d (%s): %s", p, G.n ? G.setup.name[p] : "?", why);
    pthread_mutex_lock(&G.send_mx[p]);
    close(G.peer_fd[p]);
    G.peer_fd[p] = -1;
    pthread_mutex_unlock(&G.send_mx[p]);
    free(G.peer_rd[p]);
    G.peer_rd[p] = NULL;
    /* 5.7: we keep waiting on p; the server queries everyone and announces its offline tick */
}

static void net_loop(void)
{
    int64_t last_hb = 0;
    while (!G.quit) {
        /* Snapshot which fd sits in which slot. A pending connection can be promoted into
         * the peer table mid-loop; without the snapshot we would read its fd twice and block. */
        int peer_snap[MAX_P], pend_snap[MAX_P];
        for (int p = 0; p < MAX_P; p++) {
            peer_snap[p] = G.peer_fd[p];
            pend_snap[p] = G.pending[p].fd;
        }
        fd_set rs;
        FD_ZERO(&rs);
        int maxfd = G.listen_fd;
        FD_SET(G.listen_fd, &rs);
        if (G.server_alive) {
            FD_SET(G.server_fd, &rs);
            if (G.server_fd > maxfd)
                maxfd = G.server_fd;
        }
        for (int p = 0; p < MAX_P; p++) {
            if (G.peer_fd[p] >= 0) {
                FD_SET(G.peer_fd[p], &rs);
                if (G.peer_fd[p] > maxfd)
                    maxfd = G.peer_fd[p];
            }
            if (G.pending[p].fd >= 0) {
                FD_SET(G.pending[p].fd, &rs);
                if (G.pending[p].fd > maxfd)
                    maxfd = G.pending[p].fd;
            }
        }
        struct timeval tv = {0, 100 * 1000};
        if (select(maxfd + 1, &rs, NULL, NULL, &tv) < 0) {
            if (errno == EINTR)
                continue;
            perror("select");
            break;
        }

        if (FD_ISSET(G.listen_fd, &rs)) {
            pthread_mutex_lock(&G.mx);
            on_accept();
            pthread_mutex_unlock(&G.mx);
        }
        for (int p = 0; p < MAX_P; p++) {
            if (peer_snap[p] >= 0 && G.peer_fd[p] == peer_snap[p] && FD_ISSET(peer_snap[p], &rs) &&
                !pump(G.peer_fd[p], G.peer_rd[p], on_peer_message, p)) {
                pthread_mutex_lock(&G.mx);
                close_peer(p, "connection closed");
                pthread_mutex_unlock(&G.mx);
            }
            if (pend_snap[p] >= 0 && G.pending[p].fd == pend_snap[p] && FD_ISSET(pend_snap[p], &rs) &&
                !pump(G.pending[p].fd, G.pending[p].rd, pending_handler, p)) {
                pthread_mutex_lock(&G.mx);
                if (G.pending[p].fd >= 0) { /* may have been promoted inside pump */
                    close(G.pending[p].fd);
                    free(G.pending[p].rd);
                    G.pending[p].fd = -1;
                }
                pthread_mutex_unlock(&G.mx);
            }
        }

        /* The server after the peers: a dropped player's last tick reaches us over its peer link
         * before the server can notice the drop, so read that first; answering a command query
         * (5.7) before it would leave the tick out of our inventory and freeze it out for good. */
        if (G.server_alive && FD_ISSET(G.server_fd, &rs) && !pump(G.server_fd, G.server_rd, server_handler, -1)) {
            pthread_mutex_lock(&G.mx);
            if (G.state != C_ENDED)
                say("lost the server; the match goes on without disconnect handling, cards or reconciliation");
            G.server_alive = false;
            pthread_mutex_lock(&G.send_mx[SERVER]);
            close(G.server_fd);
            G.server_fd = -1;
            pthread_mutex_unlock(&G.send_mx[SERVER]);
            if (G.state < C_RUNNING || G.rejoin_at == INT32_MAX)
                G.quit = true; /* 5.10: before the match (or our return), losing the server ends the program */
            pthread_mutex_unlock(&G.mx);
        }
        int64_t now = now_ms();
        if (G.server_alive && now - last_hb >= HEARTBEAT_MS) {
            send_server(MSG_HEARTBEAT, NULL, 0);
            last_hb = now;
        }
        pthread_mutex_lock(&G.mx);
        if (!G.ui && G.tick_done && (G.end_received || !G.server_alive || now - G.done_at > END_WAIT_MS))
            G.quit = true; /* with a UI, the player leaves the final screen with q */
        pthread_cond_broadcast(&G.cv);
        pthread_mutex_unlock(&G.mx);
    }
}

/* ---------- ui.h ---------- */

void ui_snapshot(UiSnapshot *s)
{
    pthread_mutex_lock(&G.mx);
    bool replaying = G.replay_mode;
    pthread_mutex_unlock(&G.mx);
    if (replaying) { /* the tick thread is done: the recording belongs to this thread now */
        pb_snapshot(G.rec, s);
        s->local_replay = true;
        return;
    }
    memset(s, 0, sizeof *s);
    pthread_mutex_lock(&G.mx);
    s->phase = (int)G.state;
    s->world = G.world;
    s->map = G.map;
    s->params = G.params;
    s->me = G.me;
    s->n = G.n;
    for (int k = 0; k < G.n; k++)
        memcpy(s->name[k], G.setup.name[k], sizeof s->name[k]);
    s->waiting_on = G.waiting_on;
    s->desync = G.desync;
    s->server_alive = G.server_alive;
    s->peers_up = 0;
    for (int k = 0; k < G.n; k++)
        s->peers_up += k != G.me && G.peer_fd[k] >= 0;
    s->countdown_ms = G.state == C_RUNNING && G.cur_tick == 0 ? G.start_at - now_ms() : 0;
    s->nhand = G.nhand;
    memcpy(s->hand, G.hand, sizeof s->hand);
    uint64_t wr = watched_at(G.cur_tick);
    s->watch_until = 0;
    for (int i = 0; i < 4; i++)
        if (G.mywatch[i].until > G.cur_tick && G.mywatch[i].until > s->watch_until)
            s->watch_until = G.mywatch[i].until;
    for (int r = 0; r < MAX_R; r++)
        s->watched[r] = r < G.map.n && (wr >> r & 1);
    s->ntap = 0;
    for (int i = 0; i < 4; i++)
        if (G.mytap[i].until > G.cur_tick) {
            s->tap[s->ntap].a = G.mytap[i].a;
            s->tap[s->ntap].b = G.mytap[i].b;
            s->tap[s->ntap].until = G.mytap[i].until;
            s->ntap++;
        }
    s->replay = false;
    s->no_fog = false;
    memcpy(s->ev, G.ring, sizeof s->ev);
    s->ev_seq = G.ev_seq;
    s->ev_epoch = 0;
    s->stats = G.stats;
    memset(s->march_dest, -1, sizeof s->march_dest);
    for (int i = 0; i < MAX_MARCH; i++) {
        const March *mv = &G.world.march[i];
        if (!mv->used)
            continue;
        if (mv->dest >= 0) {
            s->march_dest[i] = mv->dest;
            continue;
        }
        /* our own march, or one following our march: we hold its destination (R3.5) */
        const March *lead = mv->follow >= 0 && mv->follow < MAX_MARCH ? &G.world.march[mv->follow] : mv;
        if (lead->player != G.me)
            continue;
        for (int j = 0; j < MAX_MARCH; j++)
            if (G.reveal[j].used && G.reveal[j].id == lead->depart_id && G.reveal[j].from == lead->from) {
                s->march_dest[i] = (int8_t)G.reveal[j].dest;
                break;
            }
    }
    s->need_login = G.login && !G.net_started;
    s->connecting = G.connecting;
    snprintf(s->conn_error, sizeof s->conn_error, "%s", G.conn_error);
    snprintf(s->def_name, sizeof s->def_name, "%s", G.name);
    snprintf(s->def_server, sizeof s->def_server, "%s:%u", G.server_host, (unsigned)G.server_port);
    s->can_replay = G.tick_done && G.rec && !G.rec_failed;
    s->local_replay = false;
    s->replay_ticks = G.params.match_ticks;
    pthread_mutex_unlock(&G.mx);

    pthread_mutex_lock(&G.log_mx);
    s->nlog = G.nlog;
    memcpy(s->log, G.log, sizeof s->log);
    memcpy(s->tone, G.tone, sizeof s->tone);
    pthread_mutex_unlock(&G.log_mx);
}

bool ui_queue_move(int from, int count, int dest)
{
    pthread_mutex_lock(&G.mx);
    bool ok = G.state == C_RUNNING && queue_move(from, count, dest);
    pthread_mutex_unlock(&G.mx);
    return ok;
}

void ui_queue_fire(int region)
{
    pthread_mutex_lock(&G.mx);
    if (G.state == C_RUNNING && G.nqueue < MAX_CMDS - 4) {
        Cmd *c = &G.queue[G.nqueue++];
        memset(c, 0, sizeof *c);
        c->op = CMD_FIRE;
        c->u.fire.region = (uint8_t)region;
    }
    pthread_mutex_unlock(&G.mx);
}

bool ui_queue_join(int region)
{
    pthread_mutex_lock(&G.mx);
    int size, leader = G.state == C_RUNNING ? strongest_other(region, G.me, &size) : NO_PLAYER;
    if (leader >= 0)
        queue_join(leader, region);
    pthread_mutex_unlock(&G.mx);
    return leader >= 0;
}

void ui_queue_defect(void)
{
    pthread_mutex_lock(&G.mx);
    if (G.state == C_RUNNING) {
        Cmd c;
        memset(&c, 0, sizeof c);
        c.op = CMD_DEFECT;
        queue_cmd(&c);
    }
    pthread_mutex_unlock(&G.mx);
}

void ui_toggle_allow(int player)
{
    pthread_mutex_lock(&G.mx);
    if (G.state == C_RUNNING && player >= 0 && player < G.n && player != G.me) {
        Cmd c;
        memset(&c, 0, sizeof c);
        c.op = CMD_ALLOW;
        c.u.allow.add = (G.world.allow[G.me] >> player) & 1 ? 0 : 1;
        c.u.allow.player = (uint8_t)player;
        queue_cmd(&c);
    }
    pthread_mutex_unlock(&G.mx);
}

void ui_call(int player)
{
    pthread_mutex_lock(&G.mx);
    if (G.state == C_RUNNING && player >= 0 && player < G.n && player != G.me) {
        Cmd c;
        memset(&c, 0, sizeof c);
        c.op = CMD_LINE;
        c.u.line.open = G.world.line[G.me] == player ? 0 : 1;
        c.u.line.peer = (uint8_t)player;
        queue_cmd(&c);
    }
    pthread_mutex_unlock(&G.mx);
}

bool ui_send_line(const char *text)
{
    uint8_t buf[LINE_TEXT_MAX + 4];
    char shown[UI_LOG_LEN];
    pthread_mutex_lock(&G.mx);
    int peer = G.state == C_RUNNING ? G.world.line[G.me] : -1;
    int len = peer >= 0 ? proto_encode_line(buf, sizeof buf, text) : -1;
    if (len > 0) {
        send_dest(peer, MSG_LINE, buf, (uint16_t)len); /* straight to the other end, never via the server */
        G.line_last = now_ms();
        if (G.copy_until[peer] > G.cur_tick) { /* tapped (R6.6): the server forwards a copy to the listener */
            uint8_t copy[LINE_TEXT_MAX + 4];
            copy[0] = (uint8_t)peer;
            int n = proto_encode_line(copy + 1, sizeof copy - 1, text);
            if (n > 0)
                send_server(MSG_LINE_COPY, copy, (uint16_t)(n + 1));
        }
    }
    pthread_mutex_unlock(&G.mx);
    if (len <= 0)
        return false;
    snprintf(shown, sizeof shown, "[密線] 你 → %c：%s", 'A' + peer, text);
    log_line(TONE_LINE, shown);
    return true;
}

bool ui_use_watch(int region)
{
    pthread_mutex_lock(&G.mx);
    bool ok = region >= 0 && region < G.map.n && queue_card(CARD_WATCH, region, 0);
    pthread_mutex_unlock(&G.mx);
    return ok;
}

bool ui_use_tap(int a, int b)
{
    pthread_mutex_lock(&G.mx);
    bool ok = a >= 0 && b >= 0 && a < G.n && b < G.n && a != b && queue_card(CARD_TAP, a, b);
    pthread_mutex_unlock(&G.mx);
    return ok;
}

void ui_quit(void)
{
    pthread_mutex_lock(&G.mx);
    G.quit = true;
    pthread_cond_broadcast(&G.cv);
    pthread_mutex_unlock(&G.mx);
}

bool ui_should_exit(void)
{
    pthread_mutex_lock(&G.mx);
    bool q = G.quit;
    pthread_mutex_unlock(&G.mx);
    return q;
}

static void *net_main(void *arg)
{
    (void)arg;
    net_loop();
    ui_quit();
    return NULL;
}

/* CONNECTING: connect and send JOIN, retrying until the server is up (5.10). Returns 0 or -1. */
static int connect_and_join(int attempts)
{
    for (int attempt = 0; (G.server_fd = net_connect(G.server_host, G.server_port)) < 0; attempt++) {
        if (attempt == 0)
            say("waiting for server %s:%u ...", G.server_host, (unsigned)G.server_port);
        if (attempt >= attempts || ui_should_exit()) {
            say("cannot reach server");
            return -1;
        }
        sleep_ms(200);
    }
    pthread_mutex_lock(&G.mx);
    G.server_alive = true;
    pthread_mutex_unlock(&G.mx);
    G.server_rd = malloc(sizeof(FrameReader));
    frame_reader_init(G.server_rd);
    JoinMsg j;
    memset(&j, 0, sizeof j);
    j.version = PROTO_VERSION;
    memcpy(j.name, G.name, sizeof j.name);
    j.listen_port = G.listen_port;
    uint8_t buf[64];
    int len = proto_encode_join(buf, sizeof buf, &j);
    send_server(MSG_JOIN, buf, (uint16_t)len);
    pthread_mutex_lock(&G.mx);
    set_state(C_WAIT_SETUP);
    pthread_mutex_unlock(&G.mx);
    return 0;
}

/* The window's network thread: connect first (the window stays live meanwhile), then the usual loop. */
static void *net_connect_main(void *arg)
{
    (void)arg;
    if (connect_and_join(15) < 0) {
        pthread_mutex_lock(&G.mx);
        snprintf(G.conn_error, sizeof G.conn_error, "連不上 %s:%u，請確認 server 已啟動、位址正確",
                 G.server_host, (unsigned)G.server_port);
        G.connecting = false;
        G.net_started = false; /* back to the login form */
        pthread_mutex_unlock(&G.mx);
        return NULL;
    }
    pthread_mutex_lock(&G.mx);
    G.connecting = false;
    pthread_mutex_unlock(&G.mx);
    net_loop();
    ui_quit();
    return NULL;
}

static bool parse_server(const char *arg, char *host, size_t hostlen, uint16_t *port)
{
    char tmp[128];
    snprintf(tmp, sizeof tmp, "%s", arg);
    char *colon = strrchr(tmp, ':');
    if (colon) {
        *colon = '\0';
        long p = strtol(colon + 1, NULL, 10);
        if (p <= 0 || p > 65535)
            return false;
        *port = (uint16_t)p;
    }
    if (!tmp[0])
        return false;
    size_t len = strlen(tmp);
    if (len >= hostlen)
        return false; /* would not fit */
    memcpy(host, tmp, len + 1);
    return true;
}

bool ui_connect(const char *name, const char *server)
{
    pthread_mutex_lock(&G.mx);
    bool busy = G.net_started || G.state != C_CONNECTING;
    pthread_mutex_unlock(&G.mx);
    if (busy)
        return false;
    if (G.net_th_live) { /* the last attempt's thread has given up; collect it */
        pthread_join(G.net_th, NULL);
        G.net_th_live = false;
    }
    char host[64];
    uint16_t port = G.server_port;
    pthread_mutex_lock(&G.mx);
    if (!name || !name[0] || strlen(name) > NAME_LEN) {
        snprintf(G.conn_error, sizeof G.conn_error, "名字要 1 到 %d 個位元組", NAME_LEN);
        pthread_mutex_unlock(&G.mx);
        return false;
    }
    if (!server || !parse_server(server, host, sizeof host, &port)) {
        snprintf(G.conn_error, sizeof G.conn_error, "server 位址格式：host 或 host:port");
        pthread_mutex_unlock(&G.mx);
        return false;
    }
    snprintf(G.name, sizeof G.name, "%s", name);
    snprintf(G.server_host, sizeof G.server_host, "%s", host);
    G.server_port = port;
    G.conn_error[0] = '\0';
    G.connecting = true;
    G.net_started = true;
    pthread_mutex_unlock(&G.mx);
    if (pthread_create(&G.net_th, NULL, net_connect_main, NULL) != 0) {
        pthread_mutex_lock(&G.mx);
        snprintf(G.conn_error, sizeof G.conn_error, "pthread_create failed");
        G.connecting = G.net_started = false;
        pthread_mutex_unlock(&G.mx);
        return false;
    }
    G.net_th_live = true;
    return true;
}

static bool replay_key(int ch) { return pb_key(G.rec, ch); }
static void replay_seek(int32_t tick) { pb_seek(G.rec, tick); }

bool ui_replay_start(void)
{
    pthread_mutex_lock(&G.mx);
    bool ok = G.tick_done && G.rec && !G.rec_failed;
    if (ok && !G.replay_mode) {
        G.replay_mode = true;
        pb_restart(G.rec);
        pb_say(G.rec, TONE_NET, "重播剛才這一局：空白暫停，+/- 調速度，v 切換視角");
        ui_extra_key = replay_key;
        ui_seek = replay_seek;
    }
    pthread_mutex_unlock(&G.mx);
    return ok;
}

void ui_replay_stop(void)
{
    pthread_mutex_lock(&G.mx);
    G.replay_mode = false;
    ui_extra_key = NULL;
    ui_seek = NULL;
    pthread_mutex_unlock(&G.mx);
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [--server host:port] [--name NAME] [--bot] [--quiet] [--no-ui] [--font FILE] [--autoplay]\n"
            "          [--test-drop-at TICK]\n"
            "  --font FILE  font for the graphical interface (zh-gui); without --name it shows a login form\n"
            "  --autoplay   the bot plays for you while the interface shows the match\n",
            argv0);
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    snprintf(G.name, sizeof G.name, "player");
    snprintf(G.server_host, sizeof G.server_host, "127.0.0.1");
    G.server_port = 7700;

    static struct option opts[] = {
        {"server", required_argument, NULL, 's'},
        {"name", required_argument, NULL, 'n'},
        {"bot", no_argument, NULL, 'b'},
        {"quiet", no_argument, NULL, 'q'},
        {"no-ui", no_argument, NULL, 'U'},
        {"test-drop-at", required_argument, NULL, 'T'},
        {"font", required_argument, NULL, 'F'},
        {"autoplay", no_argument, NULL, 'P'},
        {"help", no_argument, NULL, 'h'},
        {0, 0, 0, 0},
    };
    int ch;
    bool no_ui = false, name_given = false;
    while ((ch = getopt_long(argc, argv, "s:n:bqh", opts, NULL)) != -1) {
        switch (ch) {
        case 's': {
            char *colon = strrchr(optarg, ':');
            if (colon) {
                *colon = '\0';
                G.server_port = (uint16_t)atoi(colon + 1);
            }
            snprintf(G.server_host, sizeof G.server_host, "%s", optarg);
            break;
        }
        case 'n': snprintf(G.name, sizeof G.name, "%s", optarg); name_given = true; break;
        case 'F': ui_font = optarg; break;
        case 'P': G.autoplay = true; break;
        case 'b': G.bot = true; break;
        case 'q': G.quiet = true; break;
        case 'U': no_ui = true; break;
        case 'T': G.test_drop_at = atoi(optarg); break;
        default: usage(argv[0]); return ch == 'h' ? 0 : 1;
        }
    }

    G.server_fd = -1;
    for (int i = 0; i <= MAX_P; i++)
        pthread_mutex_init(&G.send_mx[i], NULL);
    for (int p = 0; p < MAX_P; p++) {
        G.peer_fd[p] = -1;
        G.pending[p].fd = -1;
    }

    uint64_t seed = (uint64_t)now_ms() ^ ((uint64_t)getpid() << 32);
    FILE *ur = fopen("/dev/urandom", "rb");
    if (ur) {
        if (fread(&seed, sizeof seed, 1, ur) != 1)
            seed ^= 0x9e3779b9;
        fclose(ur);
    }
    rng_seed(&G.local_rng, seed);

    G.listen_fd = net_listen(0, &G.listen_port);
    if (G.listen_fd < 0) {
        perror("listen");
        return 1;
    }

    /* A human gets the interface on the main thread (macOS only lets the main thread own a window);
     * the network loop then runs on its own thread. Bots and --no-ui run it right here. */
    G.ui = !G.bot && !G.quiet && !no_ui && (!ui_needs_tty || (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)));
    if (G.ui && !ui_needs_tty) {
        /* The window connects itself (ui_connect), so it can show a login form and connection errors. */
        G.login = !name_given;
        ui_run();
        ui_quit();
        if (G.net_th_live)
            pthread_join(G.net_th, NULL);
    } else {
        if (connect_and_join(50) < 0)
            return 1;
        if (G.ui) {
            pthread_t net_th;
            if (pthread_create(&net_th, NULL, net_main, NULL) != 0) {
                perror("pthread_create");
                return 1;
            }
            ui_run();
            ui_quit();
            pthread_join(net_th, NULL);
        } else {
            net_loop();
        }
    }


    pthread_mutex_lock(&G.mx);
    G.quit = true;
    pthread_cond_broadcast(&G.cv);
    pthread_mutex_unlock(&G.mx);
    if (G.tick_started)
        pthread_join(G.tick_th, NULL);

    int rc = G.tick_done ? 0 : 1;
    for (int p = 0; p < MAX_P; p++) {
        if (G.peer_fd[p] >= 0)
            close(G.peer_fd[p]);
        free(G.peer_rd[p]);
        if (G.pending[p].fd >= 0)
            close(G.pending[p].fd);
        free(G.pending[p].rd);
    }
    if (G.server_fd >= 0)
        close(G.server_fd);
    free(G.server_rd);
    close(G.listen_fd);
    cmdlog_free(G.hist);
    pb_free(G.rec);
    return rc;
}
