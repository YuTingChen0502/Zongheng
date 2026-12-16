/* main.c - the 縱橫 player program: shared helpers, connecting, start-up (design doc 5.2, 5.6, 5.10, 5.11)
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
 * Not yet: re-meshing after a failed mesh, backup relay (P1).
 *
 * Files: main.c (helpers, connecting, main), net_thread.c, tick_thread.c, bot.c, intel.c,
 * rejoin.c, ui_bridge.c (the ui.h side); shared declarations in client.h.
 */
#include "client.h"

Client G = {.mx = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .log_mx = PTHREAD_MUTEX_INITIALIZER,
       .waiting_on = -1, .line_seen = -1, .test_drop_at = -1, .mesh_sent = -1, .server_rtt = -1,
         .test_cut_at = -1, .test_cut_peer = -1, .test_corrupt_at = -1,
         .voice_rec_pid = -1, .voice_play_pid = -1, .voice_rec_fd = -1, .voice_play_fd = -1};

const char *const cstate_name[] = {"CONNECTING", "WAIT_SETUP", "MESHING", "READY", "RUNNING", "ENDED"};

void log_line(int tone, const char *text)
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

void say(const char *fmt, ...)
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

void set_state(CState s)
{
    if (!G.quiet && !G.ui)
        say("state %s -> %s", cstate_name[G.state], cstate_name[s]);
    G.state = s;
}

void anomaly(const char *from, uint8_t type)
{
    say("anomaly: msg 0x%02x from %s in state %s, ignored", type, from, cstate_name[G.state]);
}

/* Send to a peer (0..MAX_P-1) or SERVER under that socket's own lock. The fd is read
 * under the lock so a concurrent close can't hand us a stale descriptor.
 * Send failures surface as EOF on the read side, which the network thread handles. */
void send_dest(int dest, uint8_t type, const void *p, uint16_t len)
{
    pthread_mutex_lock(&G.send_mx[dest]);
    int fd = dest == SERVER ? G.server_fd : G.peer_fd[dest];
    if (fd >= 0)
        frame_send(fd, type, p, len);
    pthread_mutex_unlock(&G.send_mx[dest]);
}

void send_server(uint8_t type, const void *p, uint16_t len)
{
    send_dest(SERVER, type, p, len);
}

/* ---------- command buffer ---------- */

/* Store one player's commands for a tick. Caller holds G.mx. Returns 0, 1 for a duplicate (the
 * sender is the same, so is the content; resent after a rejoin), -1 if out of window. */
int store_cmds(int player, uint32_t tick, const Cmd *cmds, uint8_t n)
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
bool counts(int p, int32_t t)
{
    return G.world.offline[p] ? t == G.online_from[p] : t < G.offline_from[p];
}

/* Lowest player we are still waiting on for tick t, or -1 if we have everything. Caller holds G.mx. */
int missing_for(int32_t t)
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


static bool stop_connecting(void)
{
    pthread_mutex_lock(&G.mx);
    bool stop = G.quit || G.net_stop;
    pthread_mutex_unlock(&G.mx);
    return stop;
}

/* CONNECTING: connect and send JOIN, retrying until the server is up (5.10). Returns 0 or -1. */
static int connect_and_join(int timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;
    for (int attempt = 0;; attempt++) {
        if (stop_connecting())
            return -1;
        int64_t rem = deadline - now_ms();
        if (attempt > 0 && rem <= 0) {
            say("cannot reach server");
            return -1;
        }
        int wait_ms = rem > 0 ? (int)rem : 200;
        G.server_fd = net_connect_timeout(G.server_host, G.server_port, wait_ms, stop_connecting);
        if (G.server_fd >= 0)
            break;
        if (attempt == 0)
            say("waiting for server %s:%u ...", G.server_host, (unsigned)G.server_port);
        if (stop_connecting() || now_ms() >= deadline) {
            if (!stop_connecting())
                say("cannot reach server");
            return -1;
        }
        for (int s = 0; s < 4 && !stop_connecting() && now_ms() < deadline; s++) {
            int64_t left = deadline - now_ms();
            sleep_ms(left < 50 ? left : 50);
        }
    }
    if (stop_connecting()) {
        close(G.server_fd);
        G.server_fd = -1;
        return -1;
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
    pthread_mutex_lock(&G.mx);
    int timeout_ms = G.rematch_wait ? 15000 : 3000;
    G.rematch_wait = false;
    pthread_mutex_unlock(&G.mx);
    if (connect_and_join(timeout_ms) < 0) {
        pthread_mutex_lock(&G.mx);
        if (!G.net_stop)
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
    pthread_mutex_lock(&G.mx);
    if (G.net_stop) {
        pthread_mutex_unlock(&G.mx);
        return NULL;
    }
    if (G.refused && G.state < C_RUNNING && G.login) {
        /* turned away before the match (name taken, version, mesh timeout): back to the login
         * form, which shows the reason, instead of closing the window */
        for (int p = 0; p < MAX_P; p++) {
            if (G.peer_fd[p] >= 0)
                close(G.peer_fd[p]);
            G.peer_fd[p] = -1;
            free(G.peer_rd[p]);
            G.peer_rd[p] = NULL;
            if (G.pending[p].fd >= 0)
                close(G.pending[p].fd);
            G.pending[p].fd = -1;
            free(G.pending[p].rd);
            G.pending[p].rd = NULL;
        }
        if (G.server_fd >= 0)
            close(G.server_fd);
        G.server_fd = -1;
        free(G.server_rd);
        G.server_rd = NULL;
        G.server_alive = false;
        memset(&G.setup, 0, sizeof G.setup);
        G.n = 0;
        G.mesh_sent = -1;
        G.refused = false;
        G.quit = false;
        G.state = C_CONNECTING;
        G.net_started = false;
        pthread_mutex_unlock(&G.mx);
        return NULL;
    }
    pthread_mutex_unlock(&G.mx);
    ui_quit();
    return NULL;
}

void ui_reset(void)
{
    ui_replay_stop();
    pthread_mutex_lock(&G.mx);
    G.net_stop = true;
    pthread_cond_broadcast(&G.cv);
    pthread_mutex_unlock(&G.mx);
    if (G.net_th_live) {
        pthread_join(G.net_th, NULL);
        G.net_th_live = false;
    }
    if (G.tick_started) {
        pthread_join(G.tick_th, NULL);
        G.tick_started = false;
    }
    voice_stop_all();

    for (int p = 0; p < MAX_P; p++) {
        if (G.peer_fd[p] >= 0)
            close(G.peer_fd[p]);
        G.peer_fd[p] = -1;
        free(G.peer_rd[p]);
        G.peer_rd[p] = NULL;
        if (G.pending[p].fd >= 0)
            close(G.pending[p].fd);
        G.pending[p].fd = -1;
        G.pending[p].id = -1;
        G.pending[p].promoted_to = -1;
        free(G.pending[p].rd);
        G.pending[p].rd = NULL;
        G.rtt[p] = -1;
        G.offline_from[p] = INT32_MAX;
        G.online_from[p] = INT32_MAX;
        G.frozen[p] = false;
        G.copy_until[p] = 0;
    }
    if (G.server_fd >= 0)
        close(G.server_fd);
    G.server_fd = -1;
    free(G.server_rd);
    G.server_rd = NULL;
    G.server_alive = false;
    G.server_rtt = -1;

    cmdlog_free(G.hist);
    G.hist = NULL;
    free(G.resync_buf);
    G.resync_buf = NULL;
    G.resync_len = 0;
    G.resyncs = 0;
    pb_free(G.rec);
    G.rec = NULL;
    G.rec_failed = false;

    memset(&G.setup, 0, sizeof G.setup);
    memset(&G.map, 0, sizeof G.map);
    memset(&G.params, 0, sizeof G.params);
    memset(&G.world, 0, sizeof G.world);
    memset(&G.lobby, 0, sizeof G.lobby);
    memset(G.have, 0, sizeof G.have);
    memset(G.cmds, 0, sizeof G.cmds);
    memset(G.ncmd, 0, sizeof G.ncmd);
    memset(G.queue, 0, sizeof G.queue);
    memset(G.reveal, 0, sizeof G.reveal);
    memset(G.route, 0, sizeof G.route);
    memset(G.snap, 0, sizeof G.snap);
    memset(G.in_hist, 0, sizeof G.in_hist);
    memset(G.hand, 0, sizeof G.hand);
    memset(G.card_q, 0, sizeof G.card_q);
    memset(G.notice, 0, sizeof G.notice);
    memset(G.mywatch, 0, sizeof G.mywatch);
    memset(G.mytap, 0, sizeof G.mytap);
    memset(G.ring, 0, sizeof G.ring);
    memset(&G.stats, 0, sizeof G.stats);
    for (int t = 0; t < WINDOW; t++)
        G.slot_tick[t] = G.in_tick[t] = -1;

    G.state = C_CONNECTING;
    G.me = G.n = 0;
    G.cur_tick = 0;
    G.nqueue = 0;
    G.next_depart_id = 0;
    G.start_at = 0;
    G.tick_done = false;
    G.end_received = false;
    G.done_at = 0;
    G.stat_fights = G.stat_joins = G.stat_defects = G.stat_lines = 0;
    G.stat_cards = G.stat_intel = 0;
    G.relayed = 0;
    G.mesh_sent = -1;
    G.last_dial = 0;
    G.last_ping = 0;
    G.refused = false;
    G.rejoining = false;
    G.rejoin_at = 0;
    G.catchup_to = 0;
    G.ready_sent = false;
    G.nhand = 0;
    G.ncard_q = 0;
    G.voice_sent = G.voice_heard = 0;
    G.voice_tried = false;
    G.waiting_on = -1;
    G.desync = false;
    G.line_last = 0;
    G.line_seen = -1;
    G.ev_seq = 0;
    G.ev_epoch++;
    G.connecting = false;
    G.net_started = false;
    G.net_stop = false;
    G.rematch_wait = true;
    G.conn_error[0] = '\0';

    pthread_mutex_lock(&G.log_mx);
    G.nlog = 0;
    pthread_mutex_unlock(&G.log_mx);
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


static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [--server host:port] [--name NAME] [--bot] [--quiet] [--no-ui] [--font FILE] [--autoplay]\n"
            "          [--test-drop-at TICK] [--test-no-mesh] [--test-cut-at TICK]\n"
            "          [--test-corrupt-at TICK] [--test-voice] [--llm]\n"
            "  --llm        let Claude play (with --bot, or --autoplay to watch it); see src/client/llm.c\n"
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
        {"test-no-mesh", no_argument, NULL, 'N'},
        {"test-cut-at", required_argument, NULL, 'X'},
        {"test-corrupt-at", required_argument, NULL, 'D'},
        {"test-voice", no_argument, NULL, 'V'},
        {"llm", no_argument, NULL, 'L'},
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
        case 'N': G.test_no_mesh = true; break;
        case 'X': G.test_cut_at = atoi(optarg); break;
        case 'D': G.test_corrupt_at = atoi(optarg); break;
        case 'V': G.test_voice = true; break;
        case 'L': G.llm = true; break;
        default: usage(argv[0]); return ch == 'h' ? 0 : 1;
        }
    }

    G.server_fd = -1;
    for (int i = 0; i <= MAX_P; i++)
        pthread_mutex_init(&G.send_mx[i], NULL);
    for (int p = 0; p < MAX_P; p++) {
        G.peer_fd[p] = -1;
        G.pending[p].fd = -1;
        G.rtt[p] = -1;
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

    llm_start(); /* --llm: its thread waits for the match by itself */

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
        if (connect_and_join(10000) < 0)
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
    voice_stop_all();

    int rc = G.tick_done ? 0 : 1;
    if (G.refused && (G.ui || G.quiet)) /* the interface is gone (or never said it): say why we left */
        fprintf(stderr, "%s\n", G.conn_error);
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
    if (G.listen_fd >= 0)
        close(G.listen_fd);
    cmdlog_free(G.hist);
    free(G.resync_buf);
    pb_free(G.rec);
    return rc;
}
