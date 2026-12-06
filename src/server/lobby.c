/* lobby.c - lobby, bots, start, reconciliation and the end of the match (5.6, 5.8, 5.10) */
#include "server.h"

/* ---------- bots (5.6: empty seats are filled by fork + exec) ---------- */

static void spawn_bot(void)
{
    char portstr[16], name[NAME_LEN + 1], server[32];
    snprintf(portstr, sizeof portstr, "%u", (unsigned)S.port);
    snprintf(server, sizeof server, "127.0.0.1:%s", portstr); /* bots run here; send_setup fixes the address */
    snprintf(name, sizeof name, "bot%d", ++S.bots_spawned);
    char drop_at[16];
    snprintf(drop_at, sizeof drop_at, "%u", S.test_drop_tick);
    const char *argv[16];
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
        pending += S.conn[i].fd >= 0 && !S.conn[i].joined;
    for (int k = joined_count() + pending; k < S.nplayers; k++)
        spawn_bot();
}

/* ---------- state transitions ---------- */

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
    uint8_t b[2] = {COUNTDOWN_MS >> 8, COUNTDOWN_MS & 0xff};
    broadcast(MSG_START, b, sizeof b);
    printf("[server] everyone meshed; match starts in %d ms\n", COUNTDOWN_MS);
    set_state(S_RUNNING);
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
    S.exit_code = agree ? 0 : 2;
    set_state(S_ENDED);
    S.quit = true;
}
