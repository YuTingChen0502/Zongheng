/* main.c - the 縱橫 server: connection thread, message dispatch, start-up (design doc 5.6-5.11)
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
 * Mesh timeout (5.6 step 7): whoever cannot link up in time is reseated with a bot (lobby.c).
 * Backup relay (P1): a stall report about a player whose heartbeat is fine means only that link
 * is down; the server forwards that player's command copies to the one stuck (drop.c).
 *
 * Files: main.c (connection thread, message dispatch, main), lobby.c, drop.c, rejoin.c,
 * intel.c, log_writer.c, timer.c; shared declarations in server.h.
 */
#include "server.h"

Server S;
const char *const state_name[] = {"WAIT_PLAYERS", "MESHING", "RUNNING", "ENDED"};
const char *const pstate_name[] = {"ONLINE", "SUSPECT", "DROPPING", "OFFLINE", "REJOINING"};

void set_state(ServerState st)
{
    printf("[server] state %s -> %s\n", state_name[S.state], state_name[st]);
    S.state = st;
}

void anomaly(const Conn *c, uint8_t type)
{
    /* 5.10: a message this state should never see is logged and ignored, never fatal */
    fprintf(stderr, "[server] anomaly: msg 0x%02x from %s in state %s, ignored\n",
            type, c->name[0] ? c->name : "?", state_name[S.state]);
}

/* Does player p still count for fingerprints and the final result? */
bool counted(int p)
{
    return S.pstate[p] == P_ONLINE || S.pstate[p] == P_SUSPECT;
}

int joined_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_CONN; i++)
        n += S.conn[i].fd >= 0 && S.conn[i].joined;
    return n;
}

void conn_close(int i, const char *why)
{
    Conn *c = &S.conn[i];
    if (c->fd < 0)
        return;
    printf("[server] %s (%s) disconnected: %s\n", c->name[0] ? c->name : "?",
           c->player >= 0 ? "player" : c->spectator ? "spectator" : "lobby", why);
    close(c->fd);
    free(c->rd);
    c->fd = -1;
    if (c->joined && S.state == S_WAIT_PLAYERS)
        S.lobby_dirty = true; /* sent from the main loop: we may be inside a send right now */
    c->rd = NULL;
    if (c->player >= 0 && S.state == S_RUNNING)
        request_drop(c->player, why); /* 5.10: a lost connection counts as a heartbeat timeout */
}

void send_to(int i, uint8_t type, const void *p, uint16_t len)
{
    Conn *c = &S.conn[i];
    if (c->fd >= 0 && frame_send(c->fd, type, p, len) < 0)
        conn_close(i, strerror(errno));
}

/* To every player in the match; a player still catching up on the log (rejoin) gets
 * nothing: everything it needs before its return is in the log. */
void broadcast(uint8_t type, const void *p, uint16_t len)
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
void record(uint32_t tick, int player, const uint8_t *data, uint16_t len)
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
    to_spectators(MSG_CMD_LOG, one, (uint16_t)n);
}


/* ---------- message handling: the state x message table of 5.10 ---------- */

static void on_message(int i, uint8_t type, const uint8_t *p, uint16_t len)
{
    Conn *c = &S.conn[i];
    c->last_heard = now_ms();

    switch (type) {
    case MSG_HEARTBEAT: /* last_heard already updated in every state */
        if (len == 4)
            send_to(i, MSG_HEARTBEAT, p, len); /* echoed: the client measures its delay to us (5.12) */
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
        int xi = S.by_player[who];
        bool alive = xi >= 0 && S.conn[xi].fd >= 0 && now_ms() - S.conn[xi].last_heard < HEARTBEAT_TIMEOUT_MS / 2;
        if (alive && S.pstate[who] == P_ONLINE && who != c->player)
            relay_start(c->player, who, tick); /* x is fine; only the a-x link is down: backup relay */
        else if (S.pstate[who] == P_ONLINE)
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

    case MSG_SPECTATE:
        on_spectate(i, p, len);
        return;

    case MSG_PICK_NATION:
        on_pick_nation(i, p, len);
        return;

    case MSG_JOIN: {
        JoinMsg j;
        if (c->spectator) {
            anomaly(c, type);
            return;
        }
        bool reseat = S.state == S_MESHING && S.reseating;
        if ((S.state != S_WAIT_PLAYERS && S.state != S_RUNNING && !reseat) || c->joined) {
            fprintf(stderr, "[server] join refused in state %s\n", state_name[S.state]);
            refuse(i, S.state == S_ENDED ? "這一局已經結束了" : "這一局正在開局，請等下一局");
            return;
        }
        if (proto_decode_join(p, len, &j) < 0) {
            refuse(i, "加入訊息格式錯誤");
            return;
        }
        if (j.version != PROTO_VERSION) {
            fprintf(stderr, "[server] %s speaks protocol %u, we speak %u\n", j.name, j.version, PROTO_VERSION);
            char why[96];
            snprintf(why, sizeof why, "協定版本不同（你 %u，server %u）：請用同一版程式", j.version, PROTO_VERSION);
            refuse(i, why);
            return;
        }
        for (int k = 0; S.state == S_WAIT_PLAYERS && k < MAX_CONN; k++)
            if (k != i && S.conn[k].fd >= 0 && S.conn[k].joined && strcmp(S.conn[k].name, j.name) == 0) {
                refuse(i, "這個名稱已經有人用了，請換一個");
                return;
            }
        if (S.state == S_RUNNING) {
            rejoin(i, &j);
            return;
        }
        if (S.room_map >= 0 && !reseat && !S.start_asked && joined_count() >= S.nplayers) {
            if (S.nplayers >= room_max()) { /* the map has a capital for no one more */
                char why[96];
                snprintf(why, sizeof why, "房間已滿：%s最多 %d 人", room_maps[S.room_map].name, room_max());
                refuse(i, why);
                return;
            }
            S.nplayers++; /* room to spare on this map: the room grows by a seat */
            room_resolve_map();
        }
        c->joined = true;
        c->pick = 0;
        memcpy(c->name, j.name, sizeof c->name);
        c->port = j.listen_port;
        c->ip = net_peer_ipv4(c->fd);
        if (reseat) {
            if (!reseat_join(i))
                refuse(i, "這一局正在開局，請等下一局");
            return;
        }
        printf("[server] %s joined (%d/%d)\n", c->name, joined_count(), S.nplayers);
        if (joined_count() == S.nplayers && (S.room_map < 0 || S.start_asked))
            begin_game();
        else
            S.lobby_dirty = true;
        return;
    }

    case MSG_REJOIN_READY:
        if (S.state != S_RUNNING || c->player < 0 || S.pstate[c->player] != P_REJOINING) {
            anomaly(c, type);
            return;
        }
        rejoin_ready(i);
        return;

    case MSG_MESH_STATUS:
        if (S.state != S_MESHING || c->player < 0 || len != 2) {
            anomaly(c, type);
            return;
        }
        if (p[0] == S.setup.epoch)
            S.mesh_links[c->player] = p[1];
        return;

    case MSG_MESH_DONE:
        if (S.state != S_MESHING || c->player < 0 || len != 1) {
            anomaly(c, type);
            return;
        }
        if (p[0] != S.setup.epoch || S.reseating)
            return; /* done with a mesh round that has since been replaced */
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
        relay_copy(c->player, p, len);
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

    case MSG_WORLD_DUMP:
        if (S.state != S_RUNNING || c->player < 0) {
            anomaly(c, type);
            return;
        }
        on_world_dump(c->player, p, len);
        return;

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

/* ---------- the room's size and map, set from the lobby (--room) ---------- */

int room_max(void)
{
    return S.room_map >= 0 ? room_maps[S.room_map].max : S.nplayers;
}

static void pick_map(void);

/* S.map_path for the room's map and size. A new map (or a 問鼎 map for another size) drops the nation picks. */
void room_resolve_map(void)
{
    static char path[2][64];
    static int which;
    if (S.room_map < 0)
        return;
    const char *old = S.map_path;
    which ^= 1;
    const RoomMap *rm = &room_maps[S.room_map];
    S.map_path = NULL;
    if (rm->file) {
        snprintf(path[which], sizeof path[which], "%s", rm->file);
        S.map_path = path[which];
    } else if (S.room_map == ROOM_MAP_CLASSIC) {
        const char *pre[2] = {S.preset == PRESET_STANDARD ? "std" : "short", S.preset == PRESET_STANDARD ? "short" : "std"};
        for (int i = 0; i < 2 && !S.map_path; i++) {
            snprintf(path[which], sizeof path[which], "maps/classic/%s%d.txt", pre[i], S.nplayers);
            if (access(path[which], R_OK) == 0)
                S.map_path = path[which];
        }
    }
    if (!S.map_path) {
        pick_map(); /* 問鼎, or 棋枰 without this size */
        snprintf(path[which], sizeof path[which], "%s", S.map_path);
        S.map_path = path[which];
    }
    if (!old || strcmp(old, S.map_path) != 0) {
        S.nnations = -1;
        for (int i = 0; i < MAX_CONN; i++)
            S.conn[i].pick = 0;
    }
    S.lobby_dirty = true;
}

/* stdin `seats N` / `map ID` from the host's window. Never fewer seats than people in the room, never more
 * than the map has capitals; a map too small for the people already here is refused. */
static void room_setting(const char *line)
{
    if (S.room_map < 0 || S.state != S_WAIT_PLAYERS || S.start_asked) {
        printf("[server] the room can't be changed now\n");
        return;
    }
    int v = atoi(strchr(line, ' ') + 1), here = joined_count();
    if (line[0] == 's') {
        int lo = here > 2 ? here : 2;
        S.nplayers = v < lo ? lo : v > room_max() ? room_max() : v;
    } else {
        if (v < 0 || v >= ROOM_MAPS || room_maps[v].max < here) {
            printf("[server] map %d refused (%d in the room)\n", v, here);
            S.lobby_dirty = true;
            return;
        }
        S.room_map = v;
        if (S.nplayers > room_max())
            S.nplayers = room_max();
    }
    room_resolve_map();
    printf("[server] room: %d seats, map %s\n", S.nplayers, S.map_path);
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
        S.start_asked = true;
        if (joined_count() >= S.nplayers)
            begin_game();
        else
            fill_with_bots();
    } else if (strncmp(line, "seats ", 6) == 0 || strncmp(line, "map ", 4) == 0) {
        room_setting(line);
    } else if (strncmp(line, "status", 6) == 0) {
        printf("[server] state %s, %d/%d joined\n", state_name[S.state], joined_count(), S.nplayers);
    } else if (strncmp(line, "quit", 4) == 0) {
        S.quit = true;
    } else {
        printf("[server] commands: start | status | quit | seats N | map ID (--room)\n");
    }
}


/* Without -m: maps/short<n>.txt for the short version, maps/std<n>.txt for --standard, each
 * falling back to the other, then to maps/grid7.txt (any player count). */
static void pick_map(void)
{
    static char path[64];
    if (S.map_path)
        return;
    const char *first = S.preset == PRESET_STANDARD ? "std" : "short", *second = S.preset == PRESET_STANDARD ? "short" : "std";
    const char *pre[2] = {first, second};
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "maps/%s%d.txt", pre[i], S.nplayers);
        if (access(path, R_OK) == 0) {
            S.map_path = path;
            return;
        }
    }
    S.map_path = "maps/grid7.txt";
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [-p port] [-n players] [-m map] [-o log] [-t match_ticks] [--standard]\n"
            "          [--autostart] [--room ID] [--intro SEC] [--client path] [--test-drop-bot N:TICK] [--test-no-mesh-bot N]\n"
            "          [--test-cut-bot N:TICK] [--test-corrupt-bot N:TICK] [--test-voice-bots]\n"
            "          [--llm-bots N]\n"
            "  -n          seats in the match (default 4)\n"
            "  -m          map file (default maps/short<n>.txt, or maps/std<n>.txt with --standard)\n"
            "  -t          end the match after this many ticks (default: preset length)\n"
            "  --autostart fill every seat with bots right away (tests)\n"
            "  --room ID   a room set up from the lobby: map room_maps[ID] (0 問鼎 1 合縱 2 棋枰 3 赤壁 4 會盟 5 鴻門);\n"
            "              stdin 'seats N' / 'map ID' change it, it grows as people join, and starts only on 'start'\n"
            "  --intro SEC lengthen the start countdown by SEC (up to %d): zh-gui plays its intro over the map then\n"
            "  --test-drop-bot N:TICK  bot N vanishes at TICK after a partial send (5.7 test)\n"
            "  --test-no-mesh-bot N    bot N never links with its peers (mesh timeout test)\n"
            "  --test-cut-bot N:TICK   bot N cuts its link to one peer at TICK, for good (backup relay test)\n"
            "  --test-corrupt-bot N:TICK  bot N's world goes wrong at TICK (resync test)\n"
            "  --llm-bots N            the first N bots are LLM players (zh-client --llm; needs Claude credentials)\n"
            "  --test-voice-bots       every bot turns its microphone on on its first secret line (voice test)\n"
            "  stdin: 'start' fills the remaining seats with bots\n",
            argv0, INTRO_MAX_SEC);
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);

    uint16_t port = 7700;
    S.nplayers = 4;
    S.nnations = -1; /* nations_scan() on first use, once the map is known */
    S.map_path = NULL; /* pick_map() after the options */
    S.log_path = "game.zhlog";
    S.client_path = "build/zh-client";
    S.preset = PRESET_SHORT;
    S.room_map = -1;
    S.countdown_ms = COUNTDOWN_MS;

    static struct option opts[] = {
        {"standard", no_argument, NULL, 'S'},
        {"autostart", no_argument, NULL, 'A'},
        {"room", required_argument, NULL, 'R'},
        {"intro", required_argument, NULL, 'I'},
        {"client", required_argument, NULL, 'C'},
        {"test-drop-bot", required_argument, NULL, 'D'},
        {"test-no-mesh-bot", required_argument, NULL, 'M'},
        {"test-cut-bot", required_argument, NULL, 'X'},
        {"test-corrupt-bot", required_argument, NULL, 'K'},
        {"test-voice-bots", no_argument, NULL, 'V'},
        {"llm-bots", required_argument, NULL, 'L'},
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
        case 'R': S.room_map = atoi(optarg); break;
        case 'I': {
            int sec = atoi(optarg);
            sec = sec < 0 ? 0 : sec > INTRO_MAX_SEC ? INTRO_MAX_SEC : sec;
            S.countdown_ms = COUNTDOWN_MS + sec * 1000;
            break;
        }
        case 'C': S.client_path = optarg; break;
        case 'M': S.test_no_mesh_bot = atoi(optarg); break;
        case 'V': S.test_voice_bots = true; break;
        case 'L': S.llm_bots = atoi(optarg); break;
        case 'K':
            if (sscanf(optarg, "%d:%u", &S.test_corrupt_bot, &S.test_corrupt_tick) != 2) {
                usage(argv[0]);
                return 1;
            }
            break;
        case 'X':
            if (sscanf(optarg, "%d:%u", &S.test_cut_bot, &S.test_cut_tick) != 2) {
                usage(argv[0]);
                return 1;
            }
            break;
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
    if (S.room_map >= ROOM_MAPS) {
        fprintf(stderr, "--room takes a map id 0..%d\n", ROOM_MAPS - 1);
        return 1;
    }
    if (S.room_map >= 0) {
        if (S.nplayers > room_max())
            S.nplayers = room_max();
        room_resolve_map();
    }
    pick_map();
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
        FD_SET(timer_fd(), &rs);
        if (timer_fd() > maxfd)
            maxfd = timer_fd();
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
        if (FD_ISSET(timer_fd(), &rs) || r == 0)
            on_timer();
        if (S.lobby_dirty)
            lobby_send();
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
