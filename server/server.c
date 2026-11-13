/* server.c - the 縱橫 server (design doc 5.6-5.11)
 *
 * The server never computes the game. It runs the lobby, hands out the game
 * setup, starts the match once every player has meshed, watches heartbeats,
 * compares world fingerprints (5.8) and stores every tick's commands (5.12).
 *
 * Threads (5.11):
 *   - connection thread (main): one select() loop over every socket and stdin
 *   - log thread: writes command copies to disk; fed through a queue so a slow
 *     disk never blocks the connection thread
 * Timers (heartbeat timeouts) run off the select() timeout for now.
 *
 * State machine (5.10): WAIT_PLAYERS -> MESHING -> RUNNING -> ENDED.
 * Not yet: the 5.7 disconnect protocol, card relay, mesh-timeout refill.
 */
#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "buf.h"
#include "frame.h"
#include "net.h"
#include "params.h"
#include "proto.h"

#define MAX_CONN 16
#define HEARTBEAT_TIMEOUT_MS 3000 /* 〔斷線判定〕 */
#define COUNTDOWN_MS 3000         /* 〔開局倒數〕 */
#define FP_WINDOW 16

typedef enum { S_WAIT_PLAYERS, S_MESHING, S_RUNNING, S_ENDED } ServerState;
static const char *state_name[] = {"WAIT_PLAYERS", "MESHING", "RUNNING", "ENDED"};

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
 *           map_len u16 | map text | then records: tick u32 | player u8 | len u16 | tick-command payload */
static int log_open(const char *path, const SetupMsg *s)
{
    logq.f = fopen(path, "wb");
    if (!logq.f)
        return -1;
    fwrite("ZHLOG1", 1, 6, logq.f);
    put_u8(logq.f, 1);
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
    int exit_code;
    bool quit;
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
    if (c->player >= 0 && S.state == S_RUNNING) {
        c->offline = true; /* TODO 5.7: command query -> fill gaps -> offline announcement */
        printf("[server] player %d marked offline (full 5.7 handling not implemented yet)\n", c->player);
    }
}

static void send_to(int i, uint8_t type, const void *p, uint16_t len)
{
    Conn *c = &S.conn[i];
    if (c->fd >= 0 && frame_send(c->fd, type, p, len) < 0)
        conn_close(i, strerror(errno));
}

static void broadcast(uint8_t type, const void *p, uint16_t len)
{
    for (int k = 0; k < S.nplayers; k++) {
        int i = S.by_player[k];
        if (i >= 0 && S.conn[i].fd >= 0)
            send_to(i, type, p, len);
    }
}

/* ---------- bots (5.6: empty seats are filled by fork + exec) ---------- */

static void spawn_bot(void)
{
    char portstr[16], name[NAME_LEN + 1], server[32];
    snprintf(portstr, sizeof portstr, "%u", (unsigned)S.port);
    snprintf(server, sizeof server, "127.0.0.1:%s", portstr);
    snprintf(name, sizeof name, "bot%d", ++S.bots_spawned);
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return;
    }
    if (pid == 0) {
        close(S.listen_fd);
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
    Map check;
    if (map_parse_grid(&check, s->map_text, S.nplayers, err, sizeof err) < 0) {
        fprintf(stderr, "[server] bad map: %s\n", err);
        S.quit = true;
        S.exit_code = 1;
        return;
    }

    s->nplayers = (uint8_t)S.nplayers;
    s->preset = S.preset;
    s->match_ticks = S.match_ticks;
    uint64_t seed = (uint64_t)now_ms() * 0x9E3779B97F4A7C15ULL ^ (uint64_t)getpid();
    FILE *ur = fopen("/dev/urandom", "rb");
    if (ur) {
        if (fread(&seed, sizeof seed, 1, ur) != 1)
            seed ^= 0x5bd1e995;
        fclose(ur);
    }
    s->seed = seed;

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
        if (S.conn[S.by_player[p]].offline)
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
    for (int p = 0; p < S.nplayers; p++) {
        Conn *c = &S.conn[S.by_player[p]];
        if (c->offline)
            continue;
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

/* ---------- message handling: the state x message table of 5.10 ---------- */

static void on_message(int i, uint8_t type, const uint8_t *p, uint16_t len)
{
    Conn *c = &S.conn[i];
    c->last_heard = now_ms();

    switch (type) {
    case MSG_HEARTBEAT:
        return; /* last_heard already updated in every state */

    case MSG_JOIN: {
        JoinMsg j;
        if (S.state != S_WAIT_PLAYERS || c->joined) {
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
        c->joined = true;
        memcpy(c->name, j.name, sizeof c->name);
        c->port = j.listen_port;
        c->ip = net_peer_ipv4(c->fd);
        printf("[server] %s joined (%d/%d)\n", c->name, joined_count(), S.nplayers);
        if (joined_count() == S.nplayers)
            begin_game();
        return;
    }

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
        log_push(tick, c->player, p, len); /* store only; never compute, never block (5.2) */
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
        if (c->fd >= 0)
            continue;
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

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [-p port] [-n players] [-m map] [-o log] [-t match_ticks] [--standard]\n"
            "          [--autostart] [--client path]\n"
            "  -n          seats in the match (default 4)\n"
            "  -t          end the match after this many ticks (default: preset length)\n"
            "  --autostart fill every seat with bots right away (tests)\n"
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
        default: usage(argv[0]); return ch == 'h' ? 0 : 1;
        }
    }
    if (S.nplayers < 2 || S.nplayers > MAX_P) {
        fprintf(stderr, "players must be 2..%d\n", MAX_P);
        return 1;
    }
    for (int i = 0; i < MAX_CONN; i++)
        S.conn[i].fd = -1;
    for (int k = 0; k < MAX_P; k++)
        S.by_player[k] = -1;

    S.listen_fd = net_listen(port, &S.port);
    if (S.listen_fd < 0) {
        perror("listen");
        return 1;
    }
    printf("[server] listening on port %u, waiting for %d players\n", (unsigned)S.port, S.nplayers);
    if (S.autostart)
        fill_with_bots();

    while (!S.quit) {
        fd_set rs;
        FD_ZERO(&rs);
        int maxfd = S.listen_fd;
        FD_SET(S.listen_fd, &rs);
        if (stdin_open)
            FD_SET(STDIN_FILENO, &rs);
        for (int i = 0; i < MAX_CONN; i++) {
            if (S.conn[i].fd >= 0) {
                FD_SET(S.conn[i].fd, &rs);
                if (S.conn[i].fd > maxfd)
                    maxfd = S.conn[i].fd;
            }
        }
        struct timeval tv = {0, 100 * 1000};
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
        check_timers();
    }

    log_close();
    for (int i = 0; i < MAX_CONN; i++)
        if (S.conn[i].fd >= 0) {
            close(S.conn[i].fd);
            free(S.conn[i].rd);
        }
    close(S.listen_fd);
    while (waitpid(-1, NULL, 0) > 0)
        ;
    return S.exit_code;
}
