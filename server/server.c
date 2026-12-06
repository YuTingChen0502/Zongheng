/* server.c - the 縱橫 server (design doc 5.6-5.11)
 *
 * The server never computes the game. It runs the lobby, hands out the game
 * setup, starts the match once every player has meshed, watches heartbeats,
 * compares world fingerprints (5.8) and stores every tick's commands (5.12).
 *
 * Threads (5.11):
 *   - connection thread (main): one select() loop over every socket, stdin and the
 *     timer pipe; it alone touches the match state, so that state needs no lock
 *   - timer thread: wakes every TIMER_MS and writes one byte to the timer pipe; the
 *     connection thread then runs check_timers() (heartbeat timeouts, the end-of-match
 *     check, reaping bots). Same idea as a self-pipe: the clock lives in its own thread,
 *     the state changes stay in one place.
 *   - log thread: writes command copies to disk; fed through a queue so a slow
 *     disk never blocks the connection thread
 *
 * State machine (5.10): WAIT_PLAYERS -> MESHING -> RUNNING -> ENDED.
 * Each seat also has a sub-state: ONLINE -> SUSPECT -> DROPPING -> OFFLINE
 * (a suspect whose heartbeat comes back is ONLINE again).
 *
 * Disconnect (5.7): a lost connection or a silent heartbeat starts the drop of
 * player X. We ask every remaining player which of X's tick commands they hold
 * (MSG_CMD_QUERY), merge the answers with our own command copies, take the
 * last tick L anybody holds, and announce "X offline from L+1" together with
 * every command someone was missing (MSG_OFFLINE). Every client then computes
 * the same ticks with the same inputs, so fingerprints stay identical.
 * Drops are handled one at a time, in player order.
 * Rejoin (P1): a JOIN mid-match with an offline player's name takes the seat back (see rejoin()).
 * Not yet: backup relay for a single broken peer link (P1),
 * card relay, mesh-timeout refill.
 */
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "buf.h"
#include "engine.h" /* engine_commit only: the server never steps the game */
#include "frame.h"
#include "net.h"
#include "params.h"
#include "proto.h"

#define MAX_CONN 16
#define HEARTBEAT_TIMEOUT_MS 3000 /* 〔斷線判定〕 */
#define COUNTDOWN_MS 3000         /* 〔開局倒數〕 */
#define FP_WINDOW 16
#define TIMER_MS 100 /* timer thread period */
#define REJOIN_MARGIN SEC(3)    /* rejoin tick = newest logged tick + 1 + this: time for the announcement */
#define REJOIN_MIN_LEFT SEC(10) /* no rejoin this close to the end */

typedef enum { S_WAIT_PLAYERS, S_MESHING, S_RUNNING, S_ENDED } ServerState;
static const char *state_name[] = {"WAIT_PLAYERS", "MESHING", "RUNNING", "ENDED"};

/* per-seat sub-state while RUNNING (5.10) */
typedef enum { P_ONLINE, P_SUSPECT, P_DROPPING, P_OFFLINE, P_REJOINING } PlayerState;
static const char *pstate_name[] = {"ONLINE", "SUSPECT", "DROPPING", "OFFLINE", "REJOINING"};

#define RING 64 /* command copies kept in memory per player, for the 5.7 merge */

typedef struct {
    int fd;                 /* -1 = free slot */
    FrameReader *rd;
    bool joined;
    int player;             /* player id once the game is set up, else -1 */
    char name[NAME_LEN + 1];
    uint32_t ip;
    uint16_t port;
    bool mesh_done;
    bool offline;
    int64_t last_heard;
    bool reported;
    uint32_t result_tick;
    uint64_t result_fp;
} Conn;

/* A depart as seen in a player's command copy: enough to check a later destination delivery (5.5). */
typedef struct {
    bool used;
    uint16_t id;
    uint8_t from;
    uint16_t count;
    uint32_t tick;
    uint8_t commit[COMMIT_LEN];
} DepartCopy;

/* One player's tick commands keyed by tick % RING; used for our copies and for the merge. */
typedef struct {
    bool have[RING];
    uint32_t tick[RING];
    uint8_t ncmd[RING];
    Cmd cmd[RING][MAX_CMDS];
} CmdRing;

static bool ring_put(CmdRing *r, uint32_t tick, const Cmd *cmds, uint8_t n)
{
    int s = (int)(tick % RING);
    if (r->have[s] && r->tick[s] == tick)
        return false; /* already held; X sent it, so the content is the same (5.7 step 3) */
    r->have[s] = true;
    r->tick[s] = tick;
    r->ncmd[s] = n;
    memcpy(r->cmd[s], cmds, n * sizeof *cmds);
    return true;
}

/* ---------- log thread ---------- */

typedef struct LogRec {
    struct LogRec *next;
    uint32_t tick;
    uint8_t player;
    uint16_t len;
    uint8_t data[];
} LogRec;

static struct {
    pthread_mutex_t mx;
    pthread_cond_t cv;
    LogRec *head, *tail;
    bool closing;
    FILE *f;
    pthread_t th;
} logq = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, NULL, NULL, false, NULL, 0};

static void put_u8(FILE *f, uint8_t v) { fputc(v, f); }
static void put_u16(FILE *f, uint16_t v) { put_u8(f, (uint8_t)(v >> 8)); put_u8(f, (uint8_t)v); }
static void put_u32(FILE *f, uint32_t v) { put_u16(f, (uint16_t)(v >> 16)); put_u16(f, (uint16_t)v); }
static void put_u64(FILE *f, uint64_t v) { put_u32(f, (uint32_t)(v >> 32)); put_u32(f, (uint32_t)v); }

static void *log_main(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&logq.mx);
    for (;;) {
        while (!logq.head && !logq.closing)
            pthread_cond_wait(&logq.cv, &logq.mx);
        LogRec *batch = logq.head;
        logq.head = logq.tail = NULL;
        bool closing = logq.closing;
        pthread_mutex_unlock(&logq.mx);

        while (batch) { /* write outside the lock */
            LogRec *r = batch;
            batch = r->next;
            put_u32(logq.f, r->tick);
            put_u8(logq.f, r->player);
            put_u16(logq.f, r->len);
            fwrite(r->data, 1, r->len, logq.f);
            free(r);
        }
        fflush(logq.f);
        if (closing)
            return NULL;
        pthread_mutex_lock(&logq.mx);
    }
}

/* Log file: "ZHLOG1" | version u8 | players u8 | preset u8 | match_ticks u32 | seed u64 |
 *           map_len u16 | map text | then records: tick u32 | player u8 | len u16 | tick-command payload.
 * A record with player = 0x80 | p and len 0 marks player p offline from that tick (5.7, R7.4);
 * player = 0x40 | p and len 0 marks it back from that tick (rejoin, version 3).
 * Commands relayed during a drop are logged when the drop finishes, so records are not
 * strictly in tick order; a replay should index them by (tick, player). */
static int log_open(const char *path, const SetupMsg *s)
{
    logq.f = fopen(path, "wb");
    if (!logq.f)
        return -1;
    fwrite("ZHLOG1", 1, 6, logq.f);
    put_u8(logq.f, 3); /* 2: offline markers, 3: online markers */
    put_u8(logq.f, s->nplayers);
    put_u8(logq.f, s->preset);
    put_u32(logq.f, s->match_ticks);
    put_u64(logq.f, s->seed);
    put_u16(logq.f, s->map_len);
    fwrite(s->map_text, 1, s->map_len, logq.f);
    return pthread_create(&logq.th, NULL, log_main, NULL) == 0 ? 0 : -1;
}

static void log_push(uint32_t tick, int player, const uint8_t *data, uint16_t len)
{
    LogRec *r = malloc(sizeof *r + len);
    if (!r)
        return;
    r->next = NULL;
    r->tick = tick;
    r->player = (uint8_t)player;
    r->len = len;
    if (len)
        memcpy(r->data, data, len);
    pthread_mutex_lock(&logq.mx);
    if (logq.tail)
        logq.tail->next = r;
    else
        logq.head = r;
    logq.tail = r;
    pthread_cond_signal(&logq.cv);
    pthread_mutex_unlock(&logq.mx);
}

static void log_close(void)
{
    if (!logq.f)
        return;
    pthread_mutex_lock(&logq.mx);
    logq.closing = true;
    pthread_cond_signal(&logq.cv);
    pthread_mutex_unlock(&logq.mx);
    pthread_join(logq.th, NULL);
    fclose(logq.f);
    logq.f = NULL;
}

/* ---------- server state ---------- */

static struct {
    ServerState state;
    int listen_fd;
    uint16_t port;
    Conn conn[MAX_CONN];
    int nplayers;           /* seats in this match */
    int by_player[MAX_P];   /* player id -> conn index */
    SetupMsg setup;
    const char *map_path;
    const char *log_path;
    const char *client_path;
    uint8_t preset;
    uint32_t match_ticks;
    bool autostart;
    int bots_spawned;
    /* reconciliation (5.8) */
    uint32_t fp_tick[FP_WINDOW];
    uint64_t fp[FP_WINDOW][MAX_P];
    bool fp_have[FP_WINDOW][MAX_P];
    /* disconnect handling (5.7) */
    Params params;
    PlayerState pstate[MAX_P];
    CmdRing copies[MAX_P];  /* our own command copies, per player */
    int64_t copy_hi[MAX_P]; /* highest tick copied to us, -1 if none */
    uint32_t drop_queue;    /* bitmask of players waiting for their drop to start */
    int dropping;           /* player whose drop is in progress, -1 if none */
    uint32_t awaiting;      /* bitmask of players we still need an inventory from */
    CmdRing merged;         /* the dropping player's commands, merged from everyone */
    int test_drop_bot;      /* test hook: bot number that drops at test_drop_tick, 0 = none */
    uint32_t test_drop_tick;
    int exit_code;
    bool quit;
    /* intel cards (R6.6, 5.5): the server deals card kinds and relays watch and tap results */
    Map map;
    Rng card_rng;           /* the server's own dice; never the shared World seed (5.4) */
    uint8_t hand[MAX_P][8]; /* kinds dealt and not yet used */
    int nhand[MAX_P];
    struct { uint32_t tick; uint8_t region; } claimed[MAX_P][8]; /* recent file claims, to drop repeats */
    int nclaimed[MAX_P];
    DepartCopy departs[MAX_P][256]; /* from command copies, keyed by depart id, to check deliveries */
    struct { bool used; uint8_t watcher; uint64_t regions; uint32_t from, until; } watch[16];
    struct { bool used; uint8_t listener, a, b; uint32_t until; } tap[16];
    /* rejoin (P1): every log record also lives here, to bring a returning player up to date */
    uint8_t *hist;
    size_t hist_len, hist_cap;
    bool hist_broken;       /* out of memory once: the history is incomplete, so no more rejoins */
    int64_t hist_hi;        /* newest tick in the log, -1 if none */
    uint32_t fwd_below[MAX_P]; /* forward new records with a tick below this to that player (catch-up) */
    uint32_t rejoin_from[MAX_P]; /* tick the player last came back on, 0 if never */
} S;

static void set_state(ServerState st)
{
    printf("[server] state %s -> %s\n", state_name[S.state], state_name[st]);
    S.state = st;
}

static void anomaly(const Conn *c, uint8_t type)
{
    /* 5.10: a message this state should never see is logged and ignored, never fatal */
    fprintf(stderr, "[server] anomaly: msg 0x%02x from %s in state %s, ignored\n",
            type, c->name[0] ? c->name : "?", state_name[S.state]);
}

/* Does player p still count for fingerprints and the final result? */
static bool counted(int p)
{
    return S.pstate[p] == P_ONLINE || S.pstate[p] == P_SUSPECT;
}

static void request_drop(int p, const char *why);

static int joined_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_CONN; i++)
        n += S.conn[i].fd >= 0 && S.conn[i].joined;
    return n;
}

static void conn_close(int i, const char *why)
{
    Conn *c = &S.conn[i];
    if (c->fd < 0)
        return;
    printf("[server] %s (%s) disconnected: %s\n", c->name[0] ? c->name : "?",
           c->player >= 0 ? "player" : "lobby", why);
    close(c->fd);
    free(c->rd);
    c->fd = -1;
    c->rd = NULL;
    if (c->player >= 0 && S.state == S_RUNNING)
        request_drop(c->player, why); /* 5.10: a lost connection counts as a heartbeat timeout */
}

static void send_to(int i, uint8_t type, const void *p, uint16_t len)
{
    Conn *c = &S.conn[i];
    if (c->fd >= 0 && frame_send(c->fd, type, p, len) < 0)
        conn_close(i, strerror(errno));
}

/* To every player in the match; a player still catching up on the log (rejoin) gets
 * nothing: everything it needs before its return is in the log. */
static void broadcast(uint8_t type, const void *p, uint16_t len)
{
    for (int k = 0; k < S.nplayers; k++) {
        int i = S.by_player[k];
        if (i >= 0 && S.conn[i].fd >= 0 && S.pstate[k] != P_REJOINING)
            send_to(i, type, p, len);
    }
}

/* One command-log record: to the file, to the in-memory history, and on to every player
 * still catching up on ticks before its return. Encoded locally first, because a failed
 * send can close a connection and start a drop that records again. */
static void record(uint32_t tick, int player, const uint8_t *data, uint16_t len)
{
    log_push(tick, player, data, len);
    uint8_t one[LOG_REC_HDR + 1024]; /* a tick of commands is far smaller (MAX_CMDS x 38 bytes) */
    int n = proto_encode_log_rec(one, sizeof one, tick, (uint8_t)player, data, len);
    if (n < 0)
        return;
    if (S.hist_len + (size_t)n > S.hist_cap) {
        size_t cap = S.hist_cap ? S.hist_cap * 2 : 65536;
        while (cap < S.hist_len + (size_t)n)
            cap *= 2;
        uint8_t *h = realloc(S.hist, cap);
        if (!h) {
            if (!S.hist_broken)
                fprintf(stderr, "[server] out of memory for the command history; rejoining is off\n");
            S.hist_broken = true;
            return;
        }
        S.hist = h;
        S.hist_cap = cap;
    }
    memcpy(S.hist + S.hist_len, one, (size_t)n);
    S.hist_len += (size_t)n;
    if ((int64_t)tick > S.hist_hi)
        S.hist_hi = tick;
    for (int k = 0; k < S.nplayers; k++) {
        int i = S.by_player[k];
        if (i >= 0 && S.conn[i].fd >= 0 && tick < S.fwd_below[k])
            send_to(i, MSG_CMD_LOG, one, (uint16_t)n);
    }
}

/* ---------- disconnect handling (5.7) ---------- */

static void log_push(uint32_t tick, int player, const uint8_t *data, uint16_t len);
static void maybe_end(void);

static void start_next_drop(void);
static bool sending_queries; /* a failed send inside the query loop must not finish the drop early */

static void finish_drop(void)
{
    int x = S.dropping;
    /* L = the last tick of X's commands anybody holds. The first cmd_delay ticks carry no
     * commands by definition (5.6 step 5), so a player lost before sending anything is
     * offline from tick cmd_delay. */
    int64_t last = S.params.cmd_delay - 1;
    if (S.rejoin_from[x] && last < (int64_t)S.rejoin_from[x] - 1)
        last = (int64_t)S.rejoin_from[x] - 1; /* back from that tick: never offline before it */
    for (int s = 0; s < RING; s++)
        if (S.merged.have[s] && (int64_t)S.merged.tick[s] > last)
            last = S.merged.tick[s];

    static CmdBatch b;
    static uint8_t buf[FRAME_MAX_PAYLOAD];
    memset(&b, 0, sizeof b);
    b.peer = (uint8_t)x;
    b.from_tick = (uint32_t)(last + 1);
    int relayed = 0; /* commands that reached somebody but not our log: the partial delivery */
    for (int64_t t = last - RING + 1; t <= last; t++) { /* in tick order */
        if (t < 0)
            continue;
        int s = (int)(t % RING);
        if (!S.merged.have[s] || S.merged.tick[s] != (uint32_t)t)
            continue;
        b.rec[b.n].tick = (uint32_t)t;
        b.rec[b.n].ncmd = S.merged.ncmd[s];
        memcpy(b.rec[b.n].cmd, S.merged.cmd[s], S.merged.ncmd[s] * sizeof(Cmd));
        if (t > S.copy_hi[x]) { /* keep the command log complete for replay */
            uint8_t one[1024];
            int len = proto_encode_tick(one, sizeof one, (uint32_t)t, S.merged.cmd[s], S.merged.ncmd[s]);
            if (len >= 0)
                record((uint32_t)t, x, one, (uint16_t)len);
            relayed++;
        }
        b.n++;
    }
    int len = proto_encode_offline(buf, sizeof buf, &b);
    if (len < 0) {
        fprintf(stderr, "[server] cannot encode offline announcement for player %d\n", x);
        len = 0;
    }
    S.pstate[x] = P_OFFLINE;
    S.conn[S.by_player[x]].offline = true;
    S.fwd_below[x] = 0;
    record(b.from_tick, LOG_OFFLINE | x, NULL, 0); /* log marker: player x offline from this tick */
    printf("[server] player %d (%s) offline from tick %u: our copies reached tick %lld, %d command tick(s) "
           "relayed from other players, %u sent in the announcement\n",
           x, S.conn[S.by_player[x]].name, b.from_tick, (long long)S.copy_hi[x], relayed, (unsigned)b.n);
    if (len > 0)
        broadcast(MSG_OFFLINE, buf, (uint16_t)len);
    S.dropping = -1;
    S.awaiting = 0;
    start_next_drop();
    if (S.state == S_RUNNING)
        maybe_end(); /* the rest may already have finished */
}

/* 5.7 step 2: ask everyone still here which of X's commands they hold. */
static void start_next_drop(void)
{
    if (S.dropping >= 0 || !S.drop_queue || S.state != S_RUNNING)
        return;
    int x = __builtin_ctz(S.drop_queue);
    S.drop_queue &= ~(1u << x);
    S.dropping = x;
    S.merged = S.copies[x];
    S.awaiting = 0;
    uint8_t q = (uint8_t)x;
    for (int p = 0; p < S.nplayers; p++) {
        int i = S.by_player[p];
        if (p != x && counted(p) && S.conn[i].fd >= 0 && !S.conn[i].reported)
            S.awaiting |= 1u << p; /* a player who already finished the match has nothing left to compute */
    }
    sending_queries = true;
    for (int p = 0; p < S.nplayers; p++)
        if (S.awaiting & (1u << p))
            send_to(S.by_player[p], MSG_CMD_QUERY, &q, 1); /* a failed send drops p from awaiting */
    sending_queries = false;
    printf("[server] player %d (%s): command query sent to %d player(s)\n", x, S.conn[S.by_player[x]].name,
           __builtin_popcount(S.awaiting));
    if (!S.awaiting)
        finish_drop();
}

static void request_drop(int p, const char *why)
{
    if (S.state == S_RUNNING && S.pstate[p] == P_REJOINING) {
        /* nobody counts on it yet: no query, no announcement */
        printf("[server] player %d (%s) lost while rejoining (%s), back to OFFLINE\n", p,
               S.conn[S.by_player[p]].name, why);
        S.pstate[p] = P_OFFLINE;
        S.fwd_below[p] = 0;
        return;
    }
    if (S.state != S_RUNNING || S.pstate[p] == P_DROPPING || S.pstate[p] == P_OFFLINE)
        return;
    printf("[server] player %d (%s) %s -> DROPPING (%s)\n", p, S.conn[S.by_player[p]].name,
           pstate_name[S.pstate[p]], why);
    S.pstate[p] = P_DROPPING;
    S.drop_queue |= 1u << p;
    if (S.awaiting & (1u << p)) { /* lost while answering someone else's query: stop waiting for it */
        S.awaiting &= ~(1u << p);
        if (!S.awaiting && S.dropping >= 0 && !sending_queries) {
            finish_drop();
            return;
        }
    }
    start_next_drop();
}

static void on_inventory(Conn *c, const uint8_t *p, uint16_t len)
{
    static CmdBatch b;
    if (proto_decode_inventory(p, len, &b) < 0) {
        fprintf(stderr, "[server] malformed command inventory from player %d\n", c->player);
        return;
    }
    if (b.peer != S.dropping || !(S.awaiting & (1u << c->player))) {
        anomaly(c, MSG_CMD_INVENTORY); /* late or unasked: the announcement already went out */
        return;
    }
    for (int i = 0; i < b.n; i++)
        ring_put(&S.merged, b.rec[i].tick, b.rec[i].cmd, b.rec[i].ncmd);
    S.awaiting &= ~(1u << c->player);
    if (!S.awaiting)
        finish_drop();
}

/* ---------- bots (5.6: empty seats are filled by fork + exec) ---------- */

static void spawn_bot(void)
{
    char portstr[16], name[NAME_LEN + 1], server[32];
    snprintf(portstr, sizeof portstr, "%u", (unsigned)S.port);
    snprintf(server, sizeof server, "127.0.0.1:%s", portstr);
    snprintf(name, sizeof name, "bot%d", ++S.bots_spawned);
    char drop_at[16];
    bool dropper = S.test_drop_bot == S.bots_spawned;
    snprintf(drop_at, sizeof drop_at, "%u", S.test_drop_tick);
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return;
    }
    if (pid == 0) {
        close(S.listen_fd);
        if (dropper)
            execl(S.client_path, S.client_path, "--bot", "--quiet", "--server", server, "--name", name,
                  "--test-drop-at", drop_at, (char *)NULL);
        else
            execl(S.client_path, S.client_path, "--bot", "--quiet", "--server", server, "--name", name, (char *)NULL);
        perror("exec client");
        _exit(127);
    }
    printf("[server] spawned %s (pid %d)\n", name, (int)pid);
}

static void fill_with_bots(void)
{
    int pending = 0; /* bots already spawned but not yet joined still count */
    for (int i = 0; i < MAX_CONN; i++)
        pending += S.conn[i].fd >= 0 && !S.conn[i].joined;
    for (int k = joined_count() + pending; k < S.nplayers; k++)
        spawn_bot();
}

/* ---------- state transitions ---------- */

static void begin_game(void)
{
    SetupMsg *s = &S.setup;
    memset(s, 0, sizeof *s);
    char err[128];
    FILE *f = fopen(S.map_path, "r");
    if (!f) {
        fprintf(stderr, "[server] cannot open map %s\n", S.map_path);
        S.quit = true;
        S.exit_code = 1;
        return;
    }
    s->map_len = (uint16_t)fread(s->map_text, 1, MAP_TEXT_MAX, f);
    fclose(f);
    if (map_parse_grid(&S.map, s->map_text, S.nplayers, err, sizeof err) < 0) {
        fprintf(stderr, "[server] bad map: %s\n", err);
        S.quit = true;
        S.exit_code = 1;
        return;
    }

    s->nplayers = (uint8_t)S.nplayers;
    s->preset = S.preset;
    s->match_ticks = S.match_ticks;
    if (S.preset == PRESET_STANDARD) /* same parameters the clients derive from the setup */
        params_standard(&S.params, S.nplayers);
    else
        params_short(&S.params, S.nplayers);
    if (S.match_ticks)
        S.params.match_ticks = (int)S.match_ticks;
    uint64_t seed = (uint64_t)now_ms() * 0x9E3779B97F4A7C15ULL ^ (uint64_t)getpid();
    FILE *ur = fopen("/dev/urandom", "rb");
    if (ur) {
        if (fread(&seed, sizeof seed, 1, ur) != 1)
            seed ^= 0x5bd1e995;
        fclose(ur);
    }
    s->seed = seed;
    rng_seed(&S.card_rng, seed ^ ((uint64_t)now_ms() << 17) ^ 0xC2B2AE3D27D4EB4FULL); /* not derivable by clients */

    int k = 0; /* player ids follow join order, which is the order of the conn table */
    for (int i = 0; i < MAX_CONN && k < S.nplayers; i++) {
        Conn *c = &S.conn[i];
        if (c->fd < 0 || !c->joined)
            continue;
        c->player = k;
        S.by_player[k] = i;
        s->ip[k] = c->ip;
        s->port[k] = c->port;
        memcpy(s->name[k], c->name, sizeof c->name);
        k++;
    }
    static uint8_t buf[FRAME_MAX_PAYLOAD];
    for (int p = 0; p < S.nplayers; p++) {
        s->you = (uint8_t)p;
        int len = proto_encode_setup(buf, sizeof buf, s);
        send_to(S.by_player[p], MSG_GAME_SETUP, buf, (uint16_t)len);
    }
    if (log_open(S.log_path, s) < 0)
        fprintf(stderr, "[server] warning: cannot write log %s\n", S.log_path);
    printf("[server] game set up: %d players, seed %016llx, log %s\n", S.nplayers,
           (unsigned long long)seed, S.log_path);
    set_state(S_MESHING);
}

static void maybe_start(void)
{
    for (int p = 0; p < S.nplayers; p++)
        if (!S.conn[S.by_player[p]].mesh_done)
            return;
    uint8_t b[2] = {COUNTDOWN_MS >> 8, COUNTDOWN_MS & 0xff};
    broadcast(MSG_START, b, sizeof b);
    printf("[server] everyone meshed; match starts in %d ms\n", COUNTDOWN_MS);
    set_state(S_RUNNING);
}

static void check_fingerprints(uint32_t tick)
{
    int slot = (int)(tick % FP_WINDOW);
    uint64_t ref = 0;
    bool have_ref = false, mismatch = false;
    for (int p = 0; p < S.nplayers; p++) {
        if (!counted(p))
            continue;
        if (!S.fp_have[slot][p])
            return; /* not everyone has reported this tick yet */
        if (!have_ref) {
            ref = S.fp[slot][p];
            have_ref = true;
        } else if (S.fp[slot][p] != ref) {
            mismatch = true;
        }
    }
    if (mismatch) {
        printf("[server] DESYNC at tick %u:", tick);
        for (int p = 0; p < S.nplayers; p++)
            if (counted(p))
                printf(" p%d=%016llx", p, (unsigned long long)S.fp[slot][p]);
        printf("\n");
        uint8_t b[4] = {(uint8_t)(tick >> 24), (uint8_t)(tick >> 16), (uint8_t)(tick >> 8), (uint8_t)tick};
        broadcast(MSG_DESYNC, b, sizeof b);
    }
    memset(S.fp_have[slot], 0, sizeof S.fp_have[slot]);
}

static void maybe_end(void)
{
    uint64_t ref = 0;
    bool have_ref = false, agree = true;
    int reported = 0;
    if (S.dropping >= 0 || S.drop_queue)
        return; /* finish the drop first so every survivor got the same announcement */
    for (int p = 0; p < S.nplayers; p++) {
        Conn *c = &S.conn[S.by_player[p]];
        if (!counted(p) && !c->reported)
            continue; /* offline, or lost before reporting */
        if (!c->reported)
            return;
        reported++;
        if (!have_ref) {
            ref = c->result_fp;
            have_ref = true;
        } else if (c->result_fp != ref) {
            agree = false;
        }
    }
    printf("[server] all %d online players finished; final fingerprints %s (%016llx)\n", reported,
           agree ? "AGREE" : "DISAGREE", (unsigned long long)ref);
    uint8_t ok = agree ? 1 : 0;
    broadcast(MSG_END, &ok, 1);
    S.exit_code = agree ? 0 : 2;
    set_state(S_ENDED);
    S.quit = true;
}

/* ---------- intel cards (R6.6, 5.5) ----------
 * The server cannot step the game, so it trusts a client's file claim (deduplicated, capped
 * at the hand limit) but checks every card use against the kinds it dealt, and every
 * destination delivery against the commitment in that player's own command copy. */

static uint32_t server_tick(void) /* roughly the tick the match is at: the newest copy minus the delay */
{
    int64_t hi = 0;
    for (int k = 0; k < S.nplayers; k++)
        if (S.copy_hi[k] > hi)
            hi = S.copy_hi[k];
    return hi > S.params.cmd_delay ? (uint32_t)(hi - S.params.cmd_delay) : 0;
}

static void send_player(int k, uint8_t type, const void *p, uint16_t len)
{
    if (k >= 0 && k < S.nplayers && S.by_player[k] >= 0)
        send_to(S.by_player[k], type, p, len);
}

static void send_intel(int k, uint8_t type, const IntelMsg *m)
{
    uint8_t buf[64];
    int len = proto_encode_intel(buf, sizeof buf, type, m);
    if (len > 0)
        send_player(k, type, buf, (uint16_t)len);
}

static void remember_departs(int k, uint32_t tick, const Cmd *cmds, uint8_t n)
{
    for (int i = 0; i < n; i++) {
        if (cmds[i].op != CMD_DEPART)
            continue;
        uint16_t id = cmds[i].u.depart.depart_id;
        DepartCopy *d = &S.departs[k][id % 256];
        d->used = true;
        d->id = id;
        d->from = cmds[i].u.depart.from;
        d->count = cmds[i].u.depart.count;
        d->tick = tick;
        memcpy(d->commit, cmds[i].u.depart.commit, COMMIT_LEN);
    }
}

static void use_card(int k, const IntelMsg *m)
{
    int at = -1;
    for (int i = 0; i < S.nhand[k] && at < 0; i++)
        if (S.hand[k][i] == m->kind)
            at = i;
    if (at < 0) {
        printf("[server] player %d used a card it does not hold, ignored\n", k);
        return;
    }
    if (m->kind == CARD_WATCH ? m->a >= S.map.n : (m->a >= S.nplayers || m->b >= S.nplayers || m->a == m->b)) {
        printf("[server] player %d used a card on a bad target, ignored\n", k);
        return;
    }
    S.hand[k][at] = S.hand[k][--S.nhand[k]];
    IntelMsg out;
    memset(&out, 0, sizeof out);
    if (m->kind == CARD_WATCH) {
        uint64_t regions = 1ULL << m->a;
        for (int i = 0; i < S.map.nadj[m->a]; i++)
            regions |= 1ULL << S.map.adj[m->a][i];
        int slot = -1;
        for (int i = 0; i < 16 && slot < 0; i++)
            if (!S.watch[i].used || S.watch[i].until < server_tick())
                slot = i;
        if (slot < 0)
            return;
        S.watch[slot].used = true;
        S.watch[slot].watcher = (uint8_t)k;
        S.watch[slot].regions = regions;
        S.watch[slot].from = m->tick;
        S.watch[slot].until = m->tick + (uint32_t)S.params.watch_ticks;
        out.tick = S.watch[slot].from;
        out.until = S.watch[slot].until;
        out.regions = regions;
        for (int q = 0; q < S.nplayers; q++) /* the notice never names the watcher (5.5 step 3) */
            if (q != k)
                send_intel(q, MSG_WATCH_NOTICE, &out);
        printf("[server] player %d watches region %d until tick %u\n", k, m->a, out.until);
    } else {
        int slot = -1;
        for (int i = 0; i < 16 && slot < 0; i++)
            if (!S.tap[i].used || S.tap[i].until < server_tick())
                slot = i;
        if (slot < 0)
            return;
        S.tap[slot].used = true;
        S.tap[slot].listener = (uint8_t)k;
        S.tap[slot].a = m->a;
        S.tap[slot].b = m->b;
        S.tap[slot].until = m->tick + (uint32_t)S.params.tap_ticks;
        out.a = m->a;
        out.b = m->b;
        out.until = S.tap[slot].until;
        out.role = 1;
        send_intel(k, MSG_TAP_BEGIN, &out);
        out.role = 0;
        send_intel(m->a, MSG_TAP_BEGIN, &out);
        send_intel(m->b, MSG_TAP_BEGIN, &out);
        for (int e = 0; e < 2; e++) { /* R6.6: each tapped player may hear noise, rolled separately */
            int who = e ? m->b : m->a;
            if ((int)rng_below(&S.card_rng, 100) < S.params.noise_pct) {
                IntelMsg nz;
                memset(&nz, 0, sizeof nz);
                nz.a = e ? m->a : m->b;
                send_intel(who, MSG_NOISE, &nz);
            }
        }
        printf("[server] player %d taps %d<->%d until tick %u\n", k, m->a, m->b, out.until);
    }
}

static void on_intel(int k, uint8_t type, const uint8_t *p, uint16_t len)
{
    IntelMsg m;
    if (type == MSG_LINE_COPY) {
        uint8_t to;
        char text[LINE_TEXT_MAX + 1];
        uint8_t buf[LINE_TEXT_MAX + 8];
        if (len < 1 || proto_decode_line(p + 1, len - 1u, text, sizeof text) < 0) /* to u8 | line text */
            return;
        to = p[0];
        int n = proto_encode_tap_text(buf, sizeof buf, (uint8_t)k, to, text);
        for (int i = 0; i < 16 && n > 0; i++)
            if (S.tap[i].used && S.tap[i].until >= server_tick() &&
                ((S.tap[i].a == k && S.tap[i].b == to) || (S.tap[i].b == k && S.tap[i].a == to)))
                send_player(S.tap[i].listener, MSG_TAP_CONTENT, buf, (uint16_t)n);
        return;
    }
    if (proto_decode_intel(p, len, type, &m) < 0) {
        fprintf(stderr, "[server] malformed intel message 0x%02x from player %d\n", type, k);
        return;
    }
    if (type == MSG_FILE_TAKEN) {
        for (int i = 0; i < S.nclaimed[k]; i++)
            if (S.claimed[k][i].tick == m.tick && S.claimed[k][i].region == m.a)
                return; /* already dealt */
        if (S.nhand[k] >= S.params.hand_max || S.nhand[k] >= 8)
            return;
        int slot = S.nclaimed[k] < 8 ? S.nclaimed[k]++ : (int)(m.tick % 8);
        S.claimed[k][slot].tick = m.tick;
        S.claimed[k][slot].region = m.a;
        IntelMsg out;
        memset(&out, 0, sizeof out);
        out.kind = rng_below(&S.card_rng, 2) ? CARD_TAP : CARD_WATCH; /* 5.4: rolled here, told privately */
        S.hand[k][S.nhand[k]++] = out.kind;
        send_intel(k, MSG_CARD_KIND, &out);
        return;
    }
    if (type == MSG_CARD_USE) {
        use_card(k, &m);
        return;
    }
    /* MSG_DEST_DELIVER: check it against the commitment, then pass it to every watch it falls in */
    DepartCopy *d = &S.departs[k][m.id % 256];
    uint8_t commit[COMMIT_LEN];
    engine_commit(m.dest, m.nonce, m.id, commit);
    if (!d->used || d->id != m.id || memcmp(commit, d->commit, COMMIT_LEN) != 0) {
        printf("[server] player %d delivered a destination that does not match its commitment, ignored\n", k);
        return;
    }
    IntelMsg out;
    memset(&out, 0, sizeof out);
    out.a = (uint8_t)k;
    out.b = d->from;
    out.count = d->count;
    out.id = d->id;
    out.dest = m.dest;
    for (int i = 0; i < 16; i++)
        if (S.watch[i].used && S.watch[i].watcher != k && (S.watch[i].regions >> d->from & 1) &&
            d->tick >= S.watch[i].from && d->tick < S.watch[i].until)
            send_intel(S.watch[i].watcher, MSG_WATCH_RESULT, &out);
}

/* ---------- rejoin (P1) ----------
 * A JOIN mid-match with the name of an offline player takes that seat back: the player gets
 * the setup, its cards and the whole command log (in chunks of whole records), then every
 * new record while it catches up. When it says it is caught up we pick the tick it returns
 * on, a little ahead so the announcement reaches everyone before they compute that tick. */

static void rejoin(int i, const JoinMsg *j)
{
    Conn *c = &S.conn[i];
    int k = -1;
    for (int p = 0; p < S.nplayers && k < 0; p++)
        if (strncmp(S.conn[S.by_player[p]].name, j->name, sizeof c->name) == 0)
            k = p;
    const char *why = NULL;
    if (k < 0)
        why = "no player of that name in this match";
    else if (S.pstate[k] != P_OFFLINE)
        why = "that player has not been declared offline";
    else if (S.hist_broken)
        why = "the command history is incomplete";
    else if (S.hist_hi + 1 + REJOIN_MARGIN + REJOIN_MIN_LEFT >= S.params.match_ticks)
        why = "too close to the end of the match";
    if (why) {
        printf("[server] rejoin refused for %s: %s\n", j->name, why);
        conn_close(i, "rejoin refused");
        return;
    }

    S.conn[S.by_player[k]].player = -1; /* the old slot's socket is long closed; free it */
    c->joined = true;
    c->player = k;
    memcpy(c->name, j->name, sizeof c->name);
    c->port = j->listen_port;
    c->ip = net_peer_ipv4(c->fd);
    c->mesh_done = true;
    S.by_player[k] = i;
    S.setup.ip[k] = c->ip;
    S.setup.port[k] = c->port;
    S.pstate[k] = P_REJOINING;
    memset(&S.copies[k], 0, sizeof S.copies[k]);
    S.fwd_below[k] = UINT32_MAX;

    static uint8_t buf[FRAME_MAX_PAYLOAD];
    RejoinMsg w = {(uint8_t)k, 0, c->ip, c->port, server_tick()};
    int len = proto_encode_rejoin(buf, sizeof buf, &w);
    send_to(i, MSG_REJOIN, buf, (uint16_t)len);
    S.setup.you = (uint8_t)k;
    len = proto_encode_setup(buf, sizeof buf, &S.setup);
    send_to(i, MSG_GAME_SETUP, buf, (uint16_t)len);
    for (int h = 0; h < S.nhand[k]; h++) { /* the kinds it held are private: only we know them (5.4) */
        IntelMsg m;
        memset(&m, 0, sizeof m);
        m.kind = S.hand[k][h];
        send_intel(k, MSG_CARD_KIND, &m);
    }
    int chunks = 0;
    for (size_t off = 0; off < S.hist_len && c->fd >= 0; chunks++) {
        size_t end = proto_log_chunk(S.hist, S.hist_len, off, FRAME_MAX_PAYLOAD);
        if (end == off)
            break;
        send_to(i, MSG_CMD_LOG, S.hist + off, (uint16_t)(end - off));
        off = end;
    }
    printf("[server] player %d (%s) is rejoining: %zu bytes of command log in %d chunk(s), catch up to tick %u\n",
           k, c->name, S.hist_len, chunks, w.now_tick);
}

static void rejoin_ready(int i)
{
    Conn *c = &S.conn[i];
    int k = c->player;
    uint32_t back = (uint32_t)(S.hist_hi + 1 + REJOIN_MARGIN);
    if (back >= (uint32_t)S.params.match_ticks) {
        printf("[server] rejoin refused for %s: the match ends before it could return\n", c->name);
        conn_close(i, "rejoin refused");
        return;
    }
    S.pstate[k] = P_ONLINE;
    S.fwd_below[k] = back;   /* ticks before `back` still come from the log */
    S.rejoin_from[k] = back; /* a later drop is never before this (finish_drop) */
    record(back, LOG_ONLINE | k, NULL, 0);
    uint8_t buf[32];
    RejoinMsg m = {(uint8_t)k, back, c->ip, c->port, server_tick()};
    int len = proto_encode_rejoin(buf, sizeof buf, &m);
    for (int p = 0; p < S.nplayers; p++) /* also to anyone else still catching up: it must know */
        if (S.by_player[p] >= 0 && S.conn[S.by_player[p]].fd >= 0)
            send_to(S.by_player[p], MSG_REJOIN, buf, (uint16_t)len);
    printf("[server] player %d (%s) rejoins from tick %u\n", k, c->name, back);
}

/* ---------- message handling: the state x message table of 5.10 ---------- */

static void on_message(int i, uint8_t type, const uint8_t *p, uint16_t len)
{
    Conn *c = &S.conn[i];
    c->last_heard = now_ms();

    switch (type) {
    case MSG_HEARTBEAT: /* last_heard already updated in every state */
        if (c->player >= 0 && S.state == S_RUNNING && S.pstate[c->player] == P_SUSPECT) {
            S.pstate[c->player] = P_ONLINE; /* 5.10: a suspect whose heartbeat arrives is back to normal */
            printf("[server] player %d heartbeat ok, SUSPECT -> ONLINE\n", c->player);
        }
        return;

    case MSG_STALL_REPORT: {
        uint8_t who;
        uint32_t tick;
        if (S.state != S_RUNNING || c->player < 0 || proto_decode_stall(p, len, &who, &tick) < 0 ||
            who >= S.nplayers) {
            anomaly(c, type);
            return;
        }
        printf("[server] player %d is stuck at tick %u waiting for player %d\n", c->player, tick, who);
        /* 5.7 step 1: only a suspicion. The drop starts when the heartbeat stays silent for
         * 〔斷線判定〕 (check_timers) or the connection is gone. */
        if (S.pstate[who] == P_ONLINE)
            S.pstate[who] = P_SUSPECT;
        return;
    }

    case MSG_CMD_INVENTORY:
        if (S.state != S_RUNNING || c->player < 0) {
            anomaly(c, type);
            return;
        }
        on_inventory(c, p, len);
        return;

    case MSG_JOIN: {
        JoinMsg j;
        if ((S.state != S_WAIT_PLAYERS && S.state != S_RUNNING) || c->joined) {
            fprintf(stderr, "[server] join refused in state %s\n", state_name[S.state]);
            conn_close(i, "join refused");
            return;
        }
        if (proto_decode_join(p, len, &j) < 0) {
            conn_close(i, "malformed join");
            return;
        }
        if (j.version != PROTO_VERSION) {
            fprintf(stderr, "[server] %s speaks protocol %u, we speak %u\n", j.name, j.version, PROTO_VERSION);
            conn_close(i, "protocol version mismatch");
            return;
        }
        if (S.state == S_RUNNING) {
            rejoin(i, &j);
            return;
        }
        c->joined = true;
        memcpy(c->name, j.name, sizeof c->name);
        c->port = j.listen_port;
        c->ip = net_peer_ipv4(c->fd);
        printf("[server] %s joined (%d/%d)\n", c->name, joined_count(), S.nplayers);
        if (joined_count() == S.nplayers)
            begin_game();
        return;
    }

    case MSG_REJOIN_READY:
        if (S.state != S_RUNNING || c->player < 0 || S.pstate[c->player] != P_REJOINING) {
            anomaly(c, type);
            return;
        }
        rejoin_ready(i);
        return;

    case MSG_MESH_DONE:
        if (S.state != S_MESHING || c->player < 0) {
            anomaly(c, type);
            return;
        }
        c->mesh_done = true;
        printf("[server] player %d (%s) meshed\n", c->player, c->name);
        maybe_start();
        return;

    case MSG_CMD_COPY: {
        uint32_t tick;
        Cmd cmds[MAX_CMDS];
        uint8_t n;
        if (S.state != S_RUNNING || c->player < 0) {
            anomaly(c, type);
            return;
        }
        if (proto_decode_tick(p, len, &tick, cmds, &n, MAX_CMDS) < 0) {
            fprintf(stderr, "[server] malformed command copy from player %d\n", c->player);
            return;
        }
        if (S.pstate[c->player] == P_DROPPING || S.pstate[c->player] == P_OFFLINE ||
            S.pstate[c->player] == P_REJOINING)
            return; /* frozen at the query (the merge decides what counts), or not back yet */
        record(tick, c->player, p, len); /* store only; never compute, never block (5.2) */
        ring_put(&S.copies[c->player], tick, cmds, n);
        remember_departs(c->player, tick, cmds, n);
        if ((int64_t)tick > S.copy_hi[c->player])
            S.copy_hi[c->player] = tick;
        return;
    }

    case MSG_FINGERPRINT: {
        uint32_t tick;
        uint64_t fp;
        if (S.state != S_RUNNING || c->player < 0 || proto_decode_tick_fp(p, len, &tick, &fp) < 0) {
            anomaly(c, type);
            return;
        }
        int slot = (int)(tick % FP_WINDOW);
        if (S.fp_tick[slot] != tick) {
            S.fp_tick[slot] = tick;
            memset(S.fp_have[slot], 0, sizeof S.fp_have[slot]);
        }
        S.fp[slot][c->player] = fp;
        S.fp_have[slot][c->player] = true;
        check_fingerprints(tick);
        return;
    }

    case MSG_FILE_TAKEN:
    case MSG_CARD_USE:
    case MSG_DEST_DELIVER:
    case MSG_LINE_COPY:
        if (S.state != S_RUNNING || c->player < 0 || !counted(c->player)) {
            anomaly(c, type);
            return;
        }
        on_intel(c->player, type, p, len);
        return;

    case MSG_RESULT:
        if (S.state != S_RUNNING || c->player < 0 ||
            proto_decode_tick_fp(p, len, &c->result_tick, &c->result_fp) < 0) {
            anomaly(c, type);
            return;
        }
        c->reported = true;
        printf("[server] player %d finished at tick %u, fingerprint %016llx\n", c->player,
               c->result_tick, (unsigned long long)c->result_fp);
        maybe_end();
        return;

    default:
        anomaly(c, type);
    }
}

static void on_readable(int i)
{
    Conn *c = &S.conn[i];
    ssize_t n = frame_reader_fill(c->rd, c->fd);
    if (n <= 0) {
        conn_close(i, n == 0 ? "closed" : strerror(errno));
        return;
    }
    uint8_t type;
    const uint8_t *payload;
    uint16_t len;
    while (c->fd >= 0 && frame_reader_next(c->rd, &type, &payload, &len))
        on_message(i, type, payload, len);
}

static void on_accept(void)
{
    int fd = accept(S.listen_fd, NULL, NULL);
    if (fd < 0)
        return;
    for (int i = 0; i < MAX_CONN; i++) {
        Conn *c = &S.conn[i];
        if (c->fd >= 0 || c->player >= 0)
            continue; /* a seat's slot stays reserved after it disconnects */
        memset(c, 0, sizeof *c);
        c->fd = fd;
        c->player = -1;
        c->rd = malloc(sizeof *c->rd);
        if (!c->rd) {
            close(fd);
            c->fd = -1;
            return;
        }
        frame_reader_init(c->rd);
        c->last_heard = now_ms();
        net_set_nodelay(fd);
        return;
    }
    close(fd); /* table full */
}

static bool stdin_open = true;

static void on_stdin(void)
{
    char line[128];
    if (!fgets(line, sizeof line, stdin)) {
        stdin_open = false; /* EOF (e.g. run in background): stop watching it */
        return;
    }
    if (strncmp(line, "start", 5) == 0) {
        if (S.state != S_WAIT_PLAYERS) {
            printf("[server] already started\n");
            return;
        }
        printf("[server] host start: filling empty seats with bots\n");
        fill_with_bots();
    } else if (strncmp(line, "status", 6) == 0) {
        printf("[server] state %s, %d/%d joined\n", state_name[S.state], joined_count(), S.nplayers);
    } else if (strncmp(line, "quit", 4) == 0) {
        S.quit = true;
    } else {
        printf("[server] commands: start | status | quit\n");
    }
}

static void check_timers(void)
{
    int64_t now = now_ms();
    for (int i = 0; i < MAX_CONN; i++) {
        Conn *c = &S.conn[i];
        if (c->fd >= 0 && now - c->last_heard > HEARTBEAT_TIMEOUT_MS && S.state != S_ENDED)
            conn_close(i, "heartbeat timeout");
    }
    if (S.state == S_RUNNING)
        maybe_end(); /* someone may have gone offline while the rest already reported */
    while (waitpid(-1, NULL, WNOHANG) > 0)
        ; /* reap finished bots */
}

/* ---------- timer thread (5.11) ---------- */

static struct {
    pthread_t th;
    int pipe[2];      /* [0] read by the connection thread, [1] written by the timer thread */
    atomic_bool stop;
    bool running;
} T = {.pipe = {-1, -1}};

static void *timer_main(void *arg)
{
    (void)arg;
    struct timespec ts = {0, TIMER_MS * 1000000L};
    while (!atomic_load(&T.stop)) {
        nanosleep(&ts, NULL);
        ssize_t w = write(T.pipe[1], "t", 1); /* non-blocking: a full pipe already means "run the timers" */
        (void)w;
    }
    return NULL;
}

static int timer_start(void)
{
    if (pipe(T.pipe) < 0)
        return -1;
    for (int k = 0; k < 2; k++)
        fcntl(T.pipe[k], F_SETFL, fcntl(T.pipe[k], F_GETFL) | O_NONBLOCK);
    atomic_store(&T.stop, false);
    if (pthread_create(&T.th, NULL, timer_main, NULL) != 0)
        return -1;
    T.running = true;
    return 0;
}

static void timer_stop(void)
{
    if (T.running) {
        atomic_store(&T.stop, true);
        pthread_join(T.th, NULL);
        T.running = false;
    }
    for (int k = 0; k < 2; k++)
        if (T.pipe[k] >= 0)
            close(T.pipe[k]);
}

/* The timer thread ticked: drain its bytes and run the timers once. */
static void on_timer(void)
{
    char buf[64];
    while (read(T.pipe[0], buf, sizeof buf) > 0)
        ;
    check_timers();
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [-p port] [-n players] [-m map] [-o log] [-t match_ticks] [--standard]\n"
            "          [--autostart] [--client path] [--test-drop-bot N:TICK]\n"
            "  -n          seats in the match (default 4)\n"
            "  -t          end the match after this many ticks (default: preset length)\n"
            "  --autostart fill every seat with bots right away (tests)\n"
            "  --test-drop-bot N:TICK  bot N vanishes at TICK after a partial send (5.7 test)\n"
            "  stdin: 'start' fills the remaining seats with bots\n",
            argv0);
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);

    uint16_t port = 7700;
    S.nplayers = 4;
    S.map_path = "maps/grid7.txt";
    S.log_path = "game.zhlog";
    S.client_path = "build/zh-client";
    S.preset = PRESET_SHORT;

    static struct option opts[] = {
        {"standard", no_argument, NULL, 'S'},
        {"autostart", no_argument, NULL, 'A'},
        {"client", required_argument, NULL, 'C'},
        {"test-drop-bot", required_argument, NULL, 'D'},
        {"help", no_argument, NULL, 'h'},
        {0, 0, 0, 0},
    };
    int ch;
    while ((ch = getopt_long(argc, argv, "p:n:m:o:t:h", opts, NULL)) != -1) {
        switch (ch) {
        case 'p': port = (uint16_t)atoi(optarg); break;
        case 'n': S.nplayers = atoi(optarg); break;
        case 'm': S.map_path = optarg; break;
        case 'o': S.log_path = optarg; break;
        case 't': S.match_ticks = (uint32_t)strtoul(optarg, NULL, 10); break;
        case 'S': S.preset = PRESET_STANDARD; break;
        case 'A': S.autostart = true; break;
        case 'C': S.client_path = optarg; break;
        case 'D':
            if (sscanf(optarg, "%d:%u", &S.test_drop_bot, &S.test_drop_tick) != 2) {
                usage(argv[0]);
                return 1;
            }
            break;
        default: usage(argv[0]); return ch == 'h' ? 0 : 1;
        }
    }
    if (S.nplayers < 2 || S.nplayers > MAX_P) {
        fprintf(stderr, "players must be 2..%d\n", MAX_P);
        return 1;
    }
    for (int i = 0; i < MAX_CONN; i++) {
        S.conn[i].fd = -1;
        S.conn[i].player = -1;
    }
    for (int k = 0; k < MAX_P; k++) {
        S.by_player[k] = -1;
        S.copy_hi[k] = -1;
    }
    S.dropping = -1;
    S.hist_hi = -1;

    S.listen_fd = net_listen(port, &S.port);
    if (S.listen_fd < 0) {
        perror("listen");
        return 1;
    }
    printf("[server] listening on port %u, waiting for %d players\n", (unsigned)S.port, S.nplayers);
    if (timer_start() < 0) {
        perror("timer thread");
        return 1;
    }
    if (S.autostart)
        fill_with_bots();

    while (!S.quit) {
        fd_set rs;
        FD_ZERO(&rs);
        int maxfd = S.listen_fd;
        FD_SET(S.listen_fd, &rs);
        if (stdin_open)
            FD_SET(STDIN_FILENO, &rs);
        FD_SET(T.pipe[0], &rs);
        if (T.pipe[0] > maxfd)
            maxfd = T.pipe[0];
        for (int i = 0; i < MAX_CONN; i++) {
            if (S.conn[i].fd >= 0) {
                FD_SET(S.conn[i].fd, &rs);
                if (S.conn[i].fd > maxfd)
                    maxfd = S.conn[i].fd;
            }
        }
        struct timeval tv = {1, 0}; /* only a safety net: the timer pipe wakes us every TIMER_MS */
        int r = select(maxfd + 1, &rs, NULL, NULL, &tv);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            perror("select");
            break;
        }
        if (FD_ISSET(S.listen_fd, &rs))
            on_accept();
        if (stdin_open && FD_ISSET(STDIN_FILENO, &rs))
            on_stdin();
        for (int i = 0; i < MAX_CONN; i++)
            if (S.conn[i].fd >= 0 && FD_ISSET(S.conn[i].fd, &rs))
                on_readable(i);
        if (FD_ISSET(T.pipe[0], &rs) || r == 0)
            on_timer();
    }

    timer_stop();
    log_close();
    for (int i = 0; i < MAX_CONN; i++)
        if (S.conn[i].fd >= 0) {
            close(S.conn[i].fd);
            free(S.conn[i].rd);
        }
    free(S.hist);
    close(S.listen_fd);
    while (waitpid(-1, NULL, 0) > 0)
        ;
    return S.exit_code;
}
