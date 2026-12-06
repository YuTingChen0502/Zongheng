/* lobby.c - lobby, bots, start, reconciliation and the end of the match (5.6, 5.8, 5.10) */
#include "server.h"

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

void maybe_start(void)
{
    for (int p = 0; p < S.nplayers; p++)
        if (!S.conn[S.by_player[p]].mesh_done)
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
