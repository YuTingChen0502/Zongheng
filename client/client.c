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
 *   - UI thread: comes with the ncurses interface (next step); for now the
 *     tick thread prints a status line
 * Shared state is protected by G.mx; each socket also has its own send lock.
 *
 * State machine (5.10): CONNECTING -> WAIT_SETUP -> MESHING -> READY -> RUNNING -> ENDED.
 * Not yet: the 5.7 disconnect protocol, re-meshing, secret lines, cards.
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
#include "engine.h"
#include "frame.h"
#include "net.h"
#include "params.h"
#include "proto.h"

#define WINDOW 64            /* ticks of commands we can buffer ahead */
#define HEARTBEAT_MS 1000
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
    } reveal[MAX_MARCH];
    int64_t start_at;        /* local monotonic time of tick 0 */
    pthread_t tick_th;
    bool tick_started, tick_done, end_received, quit;
    int64_t done_at;
    int stat_fights;
} G = {.mx = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER};

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    /* one write per line so several programs sharing a terminal don't interleave mid-line */
    char line[512];
    int n = snprintf(line, sizeof line, "[%s] ", G.name);
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 2)
        n = (int)sizeof line - 2;
    line[n++] = '\n';
    if (write(STDERR_FILENO, line, (size_t)n) < 0)
        return;
}

static void set_state(CState s)
{
    if (!G.quiet)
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

/* Store one player's commands for a tick. Caller holds G.mx. Returns -1 if out of window or duplicate. */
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
        return -1;
    memcpy(G.cmds[slot][player], cmds, n * sizeof *cmds);
    G.ncmd[slot][player] = n;
    G.have[slot][player] = true;
    pthread_cond_broadcast(&G.cv);
    return 0;
}

/* Lowest player we are still waiting on for tick t, or -1 if we have everything. Caller holds G.mx. */
static int missing_for(int32_t t)
{
    if (t < G.params.cmd_delay)
        return -1; /* nobody could have sent commands for the first ticks (5.6 step 5) */
    int slot = (int)(t % WINDOW);
    for (int p = 0; p < G.n; p++) {
        if (G.world.offline[p])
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

/* Is region r worth walking to for player me standing with `strength` units? */
static bool bot_goal(int r, int me, int strength)
{
    const Region *g = &G.world.region[r];
    int enemy = 0;
    for (int k = 0; k < G.n; k++)
        if (k != me && g->units[k] > enemy)
            enemy = g->units[k];
    if (enemy)
        return enemy < strength;         /* only pick fights we win */
    if (g->object)
        return true;                     /* 人手 / 檔案 */
    return G.map.type[r] != REGION_GENERAL && g->owner != me; /* territory to take */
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

/* A deliberately simple strategy (P0): every 2 seconds each stack walks toward the nearest
 * object, unowned territory, or weaker enemy. It reads the full world (no fog) for now.
 * Runs on the tick thread, the only writer of G.world, so reading without the lock is safe. */
static void bot_think(void)
{
    if ((G.cur_tick + G.me) % (2 * TICKS_PER_SEC) != 0)
        return;
    for (int r = 0; r < G.map.n; r++) {
        int units = G.world.region[r].units[G.me];
        if (!units)
            continue;
        const Region *g = &G.world.region[r];
        if (g->timer_side == G.me)
            continue;                    /* busy capturing or picking up here */
        int keep = r == G.map.hq[G.me] && units > 1 ? 1 : 0;
        int step = bot_next_step(r, units - keep);
        if (step < 0)
            continue;
        pthread_mutex_lock(&G.mx);
        queue_move(r, units - keep, step);
        pthread_mutex_unlock(&G.mx);
    }
}

/* Take everything queued for execution tick `exec`: reveals due at `exec`, then new orders. */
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
        n++;
    }
    G.nqueue = 0;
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

        /* 1. our commands for t + delay: keep, send to every peer, copy to the server */
        if (t + delay < end) {
            Cmd mine[MAX_CMDS];
            if (G.bot)
                bot_think();
            uint8_t nm = drain_commands(t + delay, mine);
            int len = proto_encode_tick(buf, sizeof buf, (uint32_t)(t + delay), mine, nm);
            pthread_mutex_lock(&G.mx);
            store_cmds(G.me, (uint32_t)(t + delay), mine, nm);
            pthread_mutex_unlock(&G.mx);
            for (int p = 0; p < G.n; p++)
                if (p != G.me)
                    send_dest(p, MSG_TICK_CMDS, buf, (uint16_t)len);
            send_server(MSG_CMD_COPY, buf, (uint16_t)len);
        }

        /* 2. wait for everyone's tick-t commands */
        pthread_mutex_lock(&G.mx);
        int64_t wait_from = now_ms();
        bool stall_said = false;
        int who;
        while ((who = missing_for(t)) >= 0 && !G.quit) {
            struct timeval tv;
            gettimeofday(&tv, NULL);
            struct timespec ts = {tv.tv_sec, (long)tv.tv_usec * 1000 + 50 * 1000000L};
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&G.cv, &G.mx, &ts);
            if (!stall_said && now_ms() - wait_from > G.params.stall_report_ms) {
                say("tick %d: waiting for player %d (%s)", t, who, G.setup.name[who]);
                stall_said = true; /* TODO 5.7: send MSG_STALL_REPORT to the server */
            }
        }
        if (G.quit) {
            pthread_mutex_unlock(&G.mx);
            break;
        }

        /* 3. advance the world */
        memset(&in, 0, sizeof in);
        if (t >= delay) {
            int slot = (int)(t % WINDOW);
            for (int p = 0; p < G.n; p++) {
                in.ncmd[p] = G.ncmd[slot][p];
                memcpy(in.cmd[p], G.cmds[slot][p], in.ncmd[p] * sizeof(Cmd));
            }
        }
        engine_step(&G.world, &G.map, &G.params, &in, &ev);
        G.cur_tick = t + 1;
        fp = world_fingerprint(&G.world);
        int64_t my_score = G.world.score[G.me];
        int my_units = engine_total_units(&G.world, G.me);
        int fights = 0;
        for (int i = 0; i < ev.n; i++)
            fights += ev.ev[i].type == EV_FIGHT;
        G.stat_fights += fights;
        pthread_mutex_unlock(&G.mx);

        if ((t + 1) % G.params.reconcile_ticks == 0) { /* 5.8 */
            int len = proto_encode_tick_fp(buf, sizeof buf, (uint32_t)(t + 1), fp);
            send_server(MSG_FINGERPRINT, buf, (uint16_t)len);
        }
        if (!G.quiet && (t + 1) % TICKS_PER_SEC == 0)
            say("tick %d/%d | fp %016llx | score %lld.%02lld | units %d", t + 1, end, (unsigned long long)fp,
                (long long)(my_score / CENTI), (long long)(my_score % CENTI), my_units);
    }

    int len = proto_encode_tick_fp(buf, sizeof buf, (uint32_t)G.cur_tick, fp);
    send_server(MSG_RESULT, buf, (uint16_t)len);
    pthread_mutex_lock(&G.mx);
    say("finished at tick %d, fingerprint %016llx, score %lld.%02lld, fights seen %d", G.cur_tick,
        (unsigned long long)fp, (long long)(G.world.score[G.me] / CENTI), (long long)(G.world.score[G.me] % CENTI),
        G.stat_fights);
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
            G.peer_fd[pd->id] = pd->fd;
            G.peer_rd[pd->id] = pd->rd;
            if (!G.quiet)
                say("peer %d connected to us", pd->id);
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
    for (int t = 0; t < WINDOW; t++)
        G.slot_tick[t] = -1;
    if (!G.quiet)
        say("I am player %d of %d, seed %016llx", G.me, G.n, (unsigned long long)G.setup.seed);
    set_state(C_MESHING);

    /* 5.6 step 4: the lower id dials the higher id */
    uint8_t hello = (uint8_t)G.me;
    for (int j = G.me + 1; j < G.n; j++) {
        int fd = net_connect_ipv4(G.setup.ip[j], G.setup.port[j]);
        if (fd < 0) {
            say("cannot connect to player %d: %s", j, strerror(errno));
            continue; /* TODO: report to the server so it can re-mesh */
        }
        G.peer_fd[j] = fd;
        G.peer_rd[j] = malloc(sizeof(FrameReader));
        frame_reader_init(G.peer_rd[j]);
        frame_send(fd, MSG_HELLO, &hello, 1);
    }
    promote_pending();
    check_mesh();
}

static void on_server_message(uint8_t type, const uint8_t *p, uint16_t len)
{
    switch (type) {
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
        if (len == 4)
            say("server reports DESYNC at tick %u", (unsigned)((p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]));
        return;
    case MSG_END:
        say("match over; server says fingerprints %s", len == 1 && p[0] ? "agree" : "DISAGREE");
        G.end_received = true;
        return;
    case MSG_HEARTBEAT:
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
        if (proto_decode_tick(p, len, &tick, cmds, &n, MAX_CMDS) < 0 || store_cmds(from, tick, cmds, n) < 0)
            say("dropping bad tick commands from player %d", from); /* 5.10: out-of-range tick is an anomaly */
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
    say("lost peer %d (%s): %s", p, G.n ? G.setup.name[p] : "?", why);
    pthread_mutex_lock(&G.send_mx[p]);
    close(G.peer_fd[p]);
    G.peer_fd[p] = -1;
    pthread_mutex_unlock(&G.send_mx[p]);
    free(G.peer_rd[p]);
    G.peer_rd[p] = NULL;
    /* TODO 5.7: the server will query and announce the offline tick; until then ticks stall */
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
        if (G.server_alive && FD_ISSET(G.server_fd, &rs) && !pump(G.server_fd, G.server_rd, server_handler, -1)) {
            pthread_mutex_lock(&G.mx);
            say("lost the server; the match goes on without disconnect handling, cards or reconciliation");
            G.server_alive = false;
            pthread_mutex_lock(&G.send_mx[SERVER]);
            close(G.server_fd);
            G.server_fd = -1;
            pthread_mutex_unlock(&G.send_mx[SERVER]);
            if (G.state < C_RUNNING)
                G.quit = true; /* 5.10: before the match, losing the server ends the program */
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

        int64_t now = now_ms();
        if (G.server_alive && now - last_hb >= HEARTBEAT_MS) {
            send_server(MSG_HEARTBEAT, NULL, 0);
            last_hb = now;
        }
        pthread_mutex_lock(&G.mx);
        if (G.tick_done && (G.end_received || !G.server_alive || now - G.done_at > END_WAIT_MS))
            G.quit = true;
        pthread_cond_broadcast(&G.cv);
        pthread_mutex_unlock(&G.mx);
    }
}

static void usage(const char *argv0)
{
    fprintf(stderr, "usage: %s [--server host:port] [--name NAME] [--bot] [--quiet]\n", argv0);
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
        {"help", no_argument, NULL, 'h'},
        {0, 0, 0, 0},
    };
    int ch;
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
        case 'n': snprintf(G.name, sizeof G.name, "%s", optarg); break;
        case 'b': G.bot = true; break;
        case 'q': G.quiet = true; break;
        default: usage(argv[0]); return ch == 'h' ? 0 : 1;
        }
    }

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

    /* CONNECTING: connect and send JOIN, retrying until the server is up (5.10) */
    for (int attempt = 0; (G.server_fd = net_connect(G.server_host, G.server_port)) < 0; attempt++) {
        if (attempt == 0)
            say("waiting for server %s:%u ...", G.server_host, (unsigned)G.server_port);
        if (attempt >= 50) {
            say("cannot reach server");
            return 1;
        }
        sleep_ms(200);
    }
    G.server_alive = true;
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
    set_state(C_WAIT_SETUP);

    net_loop();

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
    return rc;
}
