/* lobby.c - lobby, bots, start, reconciliation and the end of the match (5.6, 5.8, 5.10) */
#include "server.h"

#include "cmdlog.h"
#include "worldio.h"

/* ---------- bots (5.6: empty seats are filled by fork + exec) ---------- */

static void spawn_bot(void)
{
    char portstr[16], name[NAME_LEN + 1], server[32];
    snprintf(portstr, sizeof portstr, "%u", (unsigned)S.port);
    snprintf(server, sizeof server, "127.0.0.1:%s", portstr); /* bots run here; send_setup fixes the address */
    snprintf(name, sizeof name, "bot%d", ++S.bots_spawned);
    char drop_at[16], cut_at[16], corrupt_at[16];
    snprintf(corrupt_at, sizeof corrupt_at, "%u", S.test_corrupt_tick);
    snprintf(drop_at, sizeof drop_at, "%u", S.test_drop_tick);
    snprintf(cut_at, sizeof cut_at, "%u", S.test_cut_tick);
    const char *argv[20];
    int a = 0;
    argv[a++] = S.client_path;
    argv[a++] = "--bot";
    argv[a++] = "--quiet";
    argv[a++] = "--server";
    argv[a++] = server;
    argv[a++] = "--name";
    argv[a++] = name;
    if (S.test_drop_bot == S.bots_spawned) {
        argv[a++] = "--test-drop-at";
        argv[a++] = drop_at;
    }
    if (S.test_no_mesh_bot == S.bots_spawned)
        argv[a++] = "--test-no-mesh";
    if (S.test_voice_bots)
        argv[a++] = "--test-voice";
    if (S.bots_spawned <= S.llm_bots)
        argv[a++] = "--llm";
    if (S.test_corrupt_bot == S.bots_spawned) {
        argv[a++] = "--test-corrupt-at";
        argv[a++] = corrupt_at;
    }
    if (S.test_cut_bot == S.bots_spawned) {
        argv[a++] = "--test-cut-at";
        argv[a++] = cut_at;
    }
    argv[a] = NULL;
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return;
    }
    if (pid == 0) {
        close(S.listen_fd);
        execv(S.client_path, (char *const *)argv);
        perror("exec client");
        _exit(127);
    }
    printf("[server] spawned %s (pid %d)\n", name, (int)pid);
}

void fill_with_bots(void)
{
    int pending = 0; /* bots already spawned but not yet joined still count */
    for (int i = 0; i < MAX_CONN; i++)
        pending += S.conn[i].fd >= 0 && !S.conn[i].joined && !S.conn[i].spectator;
    for (int k = joined_count() + pending; k < S.nplayers; k++)
        spawn_bot();
}

/* ---------- state transitions ---------- */

/* The capitals of a node map ("node <id> <digit> x y [label]"), in digit order: what players may pick in the lobby.
 * Grid maps have none (their HQs are not named and not moved). */
static void nations_scan(void)
{
    S.nnations = 0;
    FILE *f = S.map_path ? fopen(S.map_path, "r") : NULL;
    if (!f)
        return;
    char line[256];
    bool have[MAX_P] = {false};
    char label[MAX_P][NATION_LEN + 1];
    int node_digit[MAX_R];
    for (int r = 0; r < MAX_R; r++)
        node_digit[r] = -1;
    while (fgets(line, sizeof line, f)) {
        int id, x, y, used = 0;
        char sym, nat[64];
        if (sscanf(line, "nation %d %63s", &id, nat) == 2) { /* the 勢力's name, over the capital's city name */
            if (id >= 0 && id < MAX_R && node_digit[id] >= 0)
                snprintf(label[node_digit[id]], sizeof label[0], "%.*s", NATION_LEN, nat);
            continue;
        }
        if (sscanf(line, "node %d %c %d %d %n", &id, &sym, &x, &y, &used) < 4 || sym < '1' || sym > '0' + MAX_P)
            continue;
        int d = sym - '1';
        have[d] = true;
        if (id >= 0 && id < MAX_R)
            node_digit[id] = d;
        char *lab = used ? line + used : line + strlen(line);
        lab[strcspn(lab, "\r\n")] = '\0';
        if (*lab)
            snprintf(label[d], sizeof label[d], "%s", lab);
        else
            snprintf(label[d], sizeof label[d], "%d 號位", d + 1);
    }
    fclose(f);
    for (int d = 0; d < MAX_P; d++)
        if (have[d]) {
            S.nation_digit[S.nnations] = (uint8_t)(d + 1);
            memcpy(S.nation[S.nnations], label[d], sizeof S.nation[0]);
            S.nnations++;
        }
}

static bool nation_valid(int digit)
{
    for (int k = 0; k < S.nnations; k++)
        if (S.nation_digit[k] == digit)
            return true;
    return false;
}

/* MSG_PICK_NATION: a player in the lobby wants to start from this capital (0 = any). Refused quietly if
 * someone else has it; the next MSG_LOBBY shows everyone what stands. */
void on_pick_nation(int i, const uint8_t *p, uint16_t len)
{
    Conn *c = &S.conn[i];
    if (S.state != S_WAIT_PLAYERS || !c->joined || len != 1)
        return;
    if (S.nnations < 0)
        nations_scan();
    int d = p[0];
    if (d != 0 && !nation_valid(d))
        return;
    for (int k = 0; d && k < MAX_CONN; k++)
        if (k != i && S.conn[k].fd >= 0 && S.conn[k].joined && S.conn[k].pick == d)
            return;
    c->pick = (uint8_t)d;
    printf("[server] %s picks %s\n", c->name, d ? "a nation" : "any nation");
    S.lobby_dirty = true;
}

/* Player k starts from capital want[k]: renumber the map's HQ digits so want[k] becomes k + 1 and the capitals
 * nobody took come after the seats (and so stay neutral castles). Node maps only; one character per node line
 * changes, so the text keeps its length. */
static void apply_picks(char *text, const uint8_t *want, int n)
{
    int to[MAX_P + 1] = {0}, next = n + 1;
    for (int k = 0; k < n; k++)
        if (want[k])
            to[want[k]] = k + 1;
    for (int k = 0; k < S.nnations; k++) {
        int d = S.nation_digit[k];
        if (!to[d])
            to[d] = next++;
    }
    for (char *l = text; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
        int id, used = 0;
        if (strncmp(l, "node ", 5) != 0 || sscanf(l, "node %d %n", &id, &used) != 1 || !used)
            continue;
        char *s = l + used;
        if (*s >= '1' && *s <= '0' + MAX_P && (s[1] == ' ' || s[1] == '\t') && to[*s - '0'])
            *s = (char)('0' + to[*s - '0']);
    }
}

/* MSG_LOBBY: who is in the room so far, to everyone in it (bots included; they ignore it). */
void lobby_send(void)
{
    S.lobby_dirty = false;
    if (S.state != S_WAIT_PLAYERS)
        return;
    LobbyMsg m;
    memset(&m, 0, sizeof m);
    m.seats = (uint8_t)S.nplayers;
    m.preset = S.preset;
    m.match_ticks = S.match_ticks;
    m.map = S.room_map >= 0 ? (uint8_t)S.room_map : LOBBY_MAP_FIXED;
    m.map_max = (uint8_t)room_max();
    for (int i = 0; i < MAX_CONN && m.n < MAX_P; i++)
        if (S.conn[i].fd >= 0 && S.conn[i].joined) {
            m.pick[m.n] = S.conn[i].pick;
            memcpy(m.name[m.n++], S.conn[i].name, sizeof m.name[0]);
        }
    if (S.nnations < 0)
        nations_scan();
    /* a pick only makes sense when there is a choice: at least as many capitals as seats */
    if (S.nnations >= S.nplayers) {
        m.nnations = (uint8_t)S.nnations;
        memcpy(m.nation_digit, S.nation_digit, sizeof m.nation_digit);
        memcpy(m.nation, S.nation, sizeof m.nation);
    }
    uint8_t buf[512];
    int len = proto_encode_lobby(buf, sizeof buf, &m);
    if (len < 0)
        return;
    for (int i = 0; i < MAX_CONN; i++)
        if (S.conn[i].fd >= 0 && S.conn[i].joined)
            send_to(i, MSG_LOBBY, buf, (uint16_t)len);
}

void begin_game(void)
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
    s->map_text[s->map_len] = '\0';
    {
        /* nations picked in the lobby, in player order (= join order, as below); bots and players who did not
         * pick get the capitals left, lowest digit first */
        if (S.nnations < 0)
            nations_scan();
        uint8_t want[MAX_P] = {0};
        bool any = false;
        int k = 0;
        for (int i = 0; i < MAX_CONN && k < S.nplayers; i++)
            if (S.conn[i].fd >= 0 && S.conn[i].joined && !S.conn[i].spectator) {
                want[k] = S.nnations >= S.nplayers && nation_valid(S.conn[i].pick) ? S.conn[i].pick : 0;
                any = any || want[k];
                k++;
            }
        if (any) {
            for (int a = 0; a < S.nplayers; a++) /* fill the rest in digit order */
                for (int j = 0; !want[a] && j < S.nnations; j++) {
                    int d = S.nation_digit[j];
                    bool used = false;
                    for (int b = 0; b < S.nplayers; b++)
                        used = used || want[b] == d;
                    if (!used)
                        want[a] = (uint8_t)d;
                }
            apply_picks(s->map_text, want, S.nplayers);
        }
    }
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
    for (int p = 0; p < S.nplayers; p++)
        send_setup(p);
    spectators_setup();
    if (log_open(S.log_path, s) < 0)
        fprintf(stderr, "[server] warning: cannot write log %s\n", S.log_path);
    printf("[server] game set up: %d players, map %s, seed %016llx, log %s\n", S.nplayers, S.map_path,
           (unsigned long long)seed, S.log_path);
    S.mesh_deadline = now_ms() + MESH_TIMEOUT_MS;
    set_state(S_MESHING);
}

/* An address from 127.0.0.0/8 means "on the server's machine" (the bots we spawn connect to us
 * over loopback). That is right only for players on this machine too; anyone else must dial the
 * address it reached us on. */
uint32_t addr_for(int to, uint32_t ip)
{
    int i = S.by_player[to];
    if ((ip >> 24) != 127 || i < 0 || S.conn[i].fd < 0 || (S.conn[i].ip >> 24) == 127)
        return ip;
    uint32_t here = net_local_ipv4(S.conn[i].fd);
    return here ? here : ip;
}

/* The game setup for player p, with every address as p must dial it. */
void send_setup(int p)
{
    static SetupMsg m;
    static uint8_t buf[FRAME_MAX_PAYLOAD];
    m = S.setup;
    m.you = (uint8_t)p;
    for (int k = 0; k < S.nplayers; k++)
        m.ip[k] = addr_for(p, m.ip[k]);
    int len = proto_encode_setup(buf, sizeof buf, &m);
    if (len > 0)
        send_to(S.by_player[p], MSG_GAME_SETUP, buf, (uint16_t)len);
}

/* Say why, then hang up (MSG_REFUSED: the player sees the reason instead of a bare disconnect). */
void refuse(int i, const char *why)
{
    send_to(i, MSG_REFUSED, why, (uint16_t)strlen(why));
    conn_close(i, why);
}

/* ---------- mesh timeout (5.6 step 7) ----------
 * Not everyone linked up in time, or someone left while meshing. We take out the players who
 * cannot reach the others: repeatedly the one with the most missing links (ties: the higher id),
 * until every pair left is linked (a link counts when both ends report it). Their seats go to bots, and everyone meshes again with a new
 * epoch; links between players who keep their seats stay up. */
void mesh_timeout(const char *why)
{
    bool out[MAX_P] = {false};
    uint8_t all = (uint8_t)((1u << S.nplayers) - 1);
    uint8_t links[MAX_P];
    for (int p = 0; p < S.nplayers; p++) {
        Conn *c = &S.conn[S.by_player[p]];
        links[p] = c->mesh_done ? all : S.mesh_links[p];
        out[p] = c->fd < 0;
    }
    for (;;) {
        int worst = -1, most = 0;
        for (int p = 0; p < S.nplayers; p++) {
            if (out[p])
                continue;
            int missing = 0;
            for (int q = 0; q < S.nplayers; q++)
                if (q != p && !out[q] && !(((links[p] >> q) & 1) && ((links[q] >> p) & 1)))
                    missing++;
            if (missing >= most && missing > 0) {
                most = missing;
                worst = p;
            }
        }
        if (worst < 0)
            break;
        out[worst] = true;
    }
    int nout = 0;
    for (int p = 0; p < S.nplayers; p++)
        nout += out[p];
    printf("[server] mesh timeout (%s): %d seat(s) to refill\n", why, nout);
    if (nout == 0) { /* everyone is linked; the last MESH_DONE is just late */
        S.mesh_deadline = now_ms() + MESH_TIMEOUT_MS;
        return;
    }
    if (++S.reseats > MAX_RESEATS) {
        printf("[server] still not meshed after %d reseats; giving up\n", MAX_RESEATS);
        for (int p = 0; p < S.nplayers; p++)
            if (S.conn[S.by_player[p]].fd >= 0)
                refuse(S.by_player[p], "互連一直失敗，這局取消");
        S.exit_code = 1;
        S.quit = true;
        return;
    }
    for (int p = 0; p < S.nplayers; p++) {
        if (!out[p])
            continue;
        int i = S.by_player[p];
        printf("[server] player %d (%s) reseated: cannot reach its peers\n", p, S.conn[i].name);
        if (S.conn[i].fd >= 0)
            refuse(i, "互連逾時：連不到其他玩家（防火牆或不在同一個網段？），座位改由電腦玩家補上");
        S.conn[i].player = -1;
        S.conn[i].joined = false;
        S.by_player[p] = -1;
    }
    S.reseating = true;
    S.mesh_deadline = now_ms() + RESEAT_TIMEOUT_MS;
    for (int k = 0; k < nout; k++)
        spawn_bot();
}

/* A JOIN while reseating: the lowest empty seat. Once every seat is taken, everyone gets the
 * setup again under a new epoch. Returns false if there is no empty seat. */
bool reseat_join(int i)
{
    Conn *c = &S.conn[i];
    int k = -1;
    for (int p = 0; p < S.nplayers && k < 0; p++)
        if (S.by_player[p] < 0)
            k = p;
    if (!S.reseating || k < 0)
        return false;
    c->player = k;
    S.by_player[k] = i;
    S.setup.ip[k] = c->ip;
    S.setup.port[k] = c->port;
    memcpy(S.setup.name[k], c->name, sizeof c->name);
    printf("[server] %s takes seat %d\n", c->name, k);
    for (int p = 0; p < S.nplayers; p++)
        if (S.by_player[p] < 0)
            return true;
    S.reseating = false;
    S.setup.epoch++;
    memset(S.mesh_links, 0, sizeof S.mesh_links);
    for (int p = 0; p < S.nplayers; p++) {
        S.conn[S.by_player[p]].mesh_done = false;
        send_setup(p);
    }
    spectators_setup(); /* new names in the reseated seats */
    S.mesh_deadline = now_ms() + MESH_TIMEOUT_MS;
    printf("[server] every seat taken; meshing again (epoch %u)\n", (unsigned)S.setup.epoch);
    return true;
}

void maybe_start(void)
{
    if (S.reseating)
        return;
    for (int p = 0; p < S.nplayers; p++)
        if (S.by_player[p] < 0 || !S.conn[S.by_player[p]].mesh_done)
            return;
    uint8_t b[2] = {(uint8_t)(S.countdown_ms >> 8), (uint8_t)(S.countdown_ms & 0xff)};
    broadcast(MSG_START, b, sizeof b);
    to_spectators(MSG_START, b, sizeof b);
    printf("[server] everyone meshed; match starts in %d ms\n", S.countdown_ms);
    set_state(S_RUNNING);
}

/* Run the command log through the rules up to `tick` (whole records only), as zh-replay would.
 * False when the history is broken or a tick before `tick` lacks someone's commands. */
bool replay_log(int32_t tick, World *w)
{
    CmdLog *log = cmdlog_new(S.nplayers, S.params.match_ticks, S.params.cmd_delay);
    if (!log || S.hist_broken) {
        cmdlog_free(log);
        return false;
    }
    for (size_t off = 0; off < S.hist_len;) {
        uint32_t t;
        uint8_t pl;
        const uint8_t *pay;
        uint16_t plen;
        int used = proto_decode_log_rec(S.hist + off, S.hist_len - off, &t, &pl, &pay, &plen);
        if (used < 0)
            break;
        cmdlog_add_record(log, t, pl, pay, plen);
        off += (size_t)used;
    }
    static TickInput in;
    Events ev;
    engine_init(w, &S.map, &S.params, S.setup.seed);
    bool ok = true;
    for (int32_t t = 0; t < tick && ok; t++) {
        ok = cmdlog_input(log, w, t, &in) < 0;
        engine_step(w, &S.map, &S.params, &in, &ev);
    }
    cmdlog_free(log);
    return ok;
}

/* ---------- resync (5.8, P1) ----------
 * The fingerprint everyone should have at `tick`: the one most players report, if exactly one
 * fingerprint has the most votes. Otherwise (say 2 players, 1:1) the server replays its command log
 * to that tick with the same rules code and takes the fingerprint it computes. 0 if neither works. */
static uint64_t judge(uint32_t tick, int slot)
{
    uint64_t best = 0;
    int votes = 0, ties = 0;
    for (int p = 0; p < S.nplayers; p++) {
        if (!counted(p))
            continue;
        int c = 0;
        for (int q = 0; q < S.nplayers; q++)
            c += counted(q) && S.fp[slot][q] == S.fp[slot][p];
        if (c > votes) {
            votes = c;
            best = S.fp[slot][p];
            ties = 0;
        } else if (c == votes && S.fp[slot][p] != best) {
            ties++;
        }
    }
    if (votes > 0 && !ties)
        return best;
    /* no majority: replay the log (S.hist is the same data as the .zhlog) */
    static World w;
    uint64_t fp = replay_log((int32_t)tick, &w) ? world_fingerprint(&w) : 0;
    printf("[server] no majority at tick %u; replaying the command log says %016llx\n", tick, (unsigned long long)fp);
    return fp;
}

static void start_resync(uint32_t tick, int slot)
{
    if (S.resync.active)
        return; /* one at a time; a later check catches anyone still wrong */
    uint64_t truth = judge(tick, slot);
    int donor = -1;
    uint32_t minority = 0;
    for (int p = 0; p < S.nplayers; p++) {
        if (!counted(p))
            continue;
        if (S.fp[slot][p] == truth && truth) {
            if (donor < 0)
                donor = p;
        } else {
            minority |= 1u << p;
        }
    }
    if (donor < 0 || !minority) {
        printf("[server] resync: nobody holds a world we can trust at tick %u; only reporting\n", tick);
        return;
    }
    S.resync.active = true;
    S.resync.tick = tick;
    S.resync.fp = truth;
    S.resync.minority = minority;
    S.resync.donor = donor;
    uint8_t b[4] = {(uint8_t)(tick >> 24), (uint8_t)(tick >> 16), (uint8_t)(tick >> 8), (uint8_t)tick};
    send_to(S.by_player[donor], MSG_WORLD_REQ, b, sizeof b);
    printf("[server] resync: asking player %d for its world at tick %u\n", donor, tick);
}

/* The donor's world: check it really is the one we trust, then hand it to every player that was off. */
void on_world_dump(int k, const uint8_t *p, uint16_t len)
{
    static World w;
    if (!S.resync.active || k != S.resync.donor || len < 4)
        return;
    uint32_t tick = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    S.resync.active = false;
    if (tick != S.resync.tick || world_unpack(p + 4, len - 4u, &w) < 0 || world_fingerprint(&w) != S.resync.fp ||
        w.tick != (int32_t)tick) {
        printf("[server] resync: player %d sent a world that does not check out; giving up\n", k);
        return;
    }
    for (int q = 0; q < S.nplayers; q++)
        if ((S.resync.minority >> q) & 1 && counted(q) && S.by_player[q] >= 0) {
            send_to(S.by_player[q], MSG_RESYNC, p, len);
            printf("[server] resync: sent player %d's world at tick %u to player %d\n", k, tick, q);
        }
}

void check_fingerprints(uint32_t tick)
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
        start_resync(tick, slot);
    }
    memset(S.fp_have[slot], 0, sizeof S.fp_have[slot]);
}

void maybe_end(void)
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
    to_spectators(MSG_END, &ok, 1);
    S.exit_code = agree ? 0 : 2;
    set_state(S_ENDED);
    S.quit = true;
}
