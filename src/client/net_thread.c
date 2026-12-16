/* net_thread.c - network thread: select() over the server and every peer; message handling (5.10, 5.11) */
#include "client.h"

static void close_peer(int p, const char *why);
static FrameReader *released; /* a reader closed from inside its own pump(); pump frees it */

/* ---------- network thread: message handling (5.10, player table) ---------- */

static bool mesh_complete(void)
{
    for (int p = 0; p < G.n; p++)
        if (p != G.me && G.peer_fd[p] < 0)
            return false;
    return true;
}

/* While meshing, tell the server who we are linked with whenever that changes (it decides whom
 * to reseat on a mesh timeout, 5.6 step 7), and say so once we have everyone. */
static void check_mesh(void)
{
    if (G.state != C_MESHING)
        return;
    int links = 0;
    for (int p = 0; p < G.n; p++)
        if (p != G.me && G.peer_fd[p] >= 0)
            links |= 1 << p;
    if (links != G.mesh_sent) {
        uint8_t b[2] = {G.setup.epoch, (uint8_t)links};
        send_server(MSG_MESH_STATUS, b, 2);
        G.mesh_sent = links;
    }
    if (mesh_complete()) {
        uint8_t e = G.setup.epoch;
        send_server(MSG_MESH_DONE, &e, 1);
        set_state(C_READY);
    }
}

/* Heartbeat with our clock in it; the server echoes it, which gives us our delay to the server. */
void heartbeat(void)
{
    uint32_t t = (uint32_t)now_ms();
    uint8_t b[4] = {(uint8_t)(t >> 24), (uint8_t)(t >> 16), (uint8_t)(t >> 8), (uint8_t)t};
    send_server(MSG_HEARTBEAT, b, 4);
}

static uint32_t get_u32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* Fold a new round-trip sample into the shown value (a little smoothing so the bar does not flicker). */
static void rtt_sample(int *v, uint32_t sent)
{
    int ms = (int)((uint32_t)now_ms() - sent);
    if (ms < 0 || ms > 60000)
        return;
    *v = *v < 0 ? ms : (*v * 3 + ms + 2) / 4;
}

/* A peer link came up mid-match (a rejoin): send our stored commands again for every tick the
 * other side may still need, from max(next tick, the tick the returning player is back on).
 * Duplicates are harmless; the receiver keeps the first copy. Caller holds G.mx. */
void resend_own(int p)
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
void dial_peer(int j)
{
    uint8_t hello[2] = {(uint8_t)G.me, G.setup.epoch};
    if (G.test_no_mesh || j == G.test_cut_peer)
        return;
    int fd = net_connect_ipv4(G.setup.ip[j], G.setup.port[j], PEER_CONNECT_MS);
    heartbeat(); /* a dead address takes PEER_CONNECT_MS: keep the server from thinking we are gone */
    if (fd < 0) {
        say("cannot connect to player %d: %s", j, strerror(errno));
        return; /* we try again every REDIAL_MS; the server reseats whoever stays unreachable */
    }
    G.peer_rd[j] = malloc(sizeof(FrameReader));
    frame_reader_init(G.peer_rd[j]);
    frame_send(fd, MSG_HELLO, hello, 2);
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
        if (pd->fd < 0 || pd->id < 0 || pd->epoch > G.setup.epoch)
            continue; /* from a mesh round we have not been told about yet: hold it */
        if (pd->epoch < G.setup.epoch || pd->id >= G.n || pd->id >= G.me || G.peer_fd[pd->id] >= 0 ||
            pd->id == G.test_cut_peer) {
            say("bad hello id %d, closing", pd->id);
            close(pd->fd);
            released = pd->rd; /* pump() may still be reading from it: it frees it */
        } else {
            pthread_mutex_lock(&G.send_mx[pd->id]);
            G.peer_fd[pd->id] = pd->fd;
            pthread_mutex_unlock(&G.send_mx[pd->id]);
            G.peer_rd[pd->id] = pd->rd;
            if (!G.quiet)
                say("peer %d connected to us", pd->id);
            if (G.state == C_RUNNING)
                resend_own(pd->id); /* a rejoin: it may have missed some of our ticks */
            pd->promoted_to = pd->id; /* frames read with the HELLO belong to this peer now */
        }
        pd->fd = -1;
        pd->rd = NULL;
    }
    check_mesh();
}

/* 5.6 step 7: a new setup while meshing means someone was reseated. Links to players who kept
 * their seat stay up; the rest are closed and dialed again under the new epoch. */
static void on_remesh(const uint8_t *p, uint16_t len)
{
    static SetupMsg m;
    if (proto_decode_setup(p, len, &m) < 0 || m.nplayers != G.n || m.you != G.me || m.epoch <= G.setup.epoch) {
        anomaly("server", MSG_GAME_SETUP);
        return;
    }
    for (int k = 0; k < G.n; k++) {
        bool same = m.ip[k] == G.setup.ip[k] && m.port[k] == G.setup.port[k] && strcmp(m.name[k], G.setup.name[k]) == 0;
        if (k != G.me && !same && G.peer_fd[k] >= 0)
            close_peer(k, "seat changed");
    }
    G.setup = m;
    if (!G.quiet && !G.ui)
        say("mesh timeout: someone was reseated; meshing again (epoch %u)", (unsigned)m.epoch);
    say("有人連不上其他玩家，座位改由電腦玩家補上，重新互連");
    set_state(C_MESHING);
    G.mesh_sent = -1;
    for (int j = G.me + 1; j < G.n; j++)
        if (G.peer_fd[j] < 0)
            dial_peer(j);
    G.last_dial = now_ms();
    promote_pending();
    check_mesh();
}

static void on_setup(const uint8_t *p, uint16_t len)
{
    char err[128];
    if (G.state == C_MESHING || G.state == C_READY) {
        on_remesh(p, len);
        return;
    }
    if (G.state != C_WAIT_SETUP) {
        anomaly("server", MSG_GAME_SETUP);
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
        G.slot_tick[t] = G.in_tick[t] = -1;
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

    if (G.test_no_mesh && G.listen_fd >= 0) { /* nobody can reach us, and we reach nobody */
        close(G.listen_fd);
        G.listen_fd = -1;
    }
    for (int j = G.me + 1; j < G.n; j++)
        dial_peer(j);
    G.last_dial = now_ms();
    promote_pending();
    check_mesh();
}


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
    case MSG_RELAY: { /* 5.7 backup relay: a peer's tick commands, via the server, because our link is down */
        uint32_t tick;
        Cmd cmds[MAX_CMDS];
        uint8_t n;
        int x = len > 0 ? p[0] : -1;
        if (G.state != C_RUNNING || x < 0 || x >= G.n || x == G.me) {
            if (G.state != C_ENDED)
                anomaly("server", type);
            return;
        }
        if (G.frozen[x])
            return; /* under a drop only the announcement counts, as for a direct link */
        if (!((G.relayed >> x) & 1)) {
            G.relayed |= 1u << x;
            say("與 %s 的直連斷了，改由 server 備援轉送他的指令", G.setup.name[x]);
        }
        if (proto_decode_tick(p + 1, len - 1u, &tick, cmds, &n, MAX_CMDS) < 0 || store_cmds(x, tick, cmds, n) < 0)
            return; /* a tick we no longer need (relays overlap with the direct link) */
        pthread_cond_broadcast(&G.cv);
        return;
    }
    case MSG_WORLD_REQ:
        on_world_req(p, len);
        return;
    case MSG_RESYNC:
        on_resync(p, len);
        return;
    case MSG_HEARTBEAT:
        if (len == 4)
            rtt_sample(&G.server_rtt, get_u32(p));
        return;
    case MSG_REFUSED: {
        int n = len < sizeof G.conn_error ? len : (int)sizeof G.conn_error - 1;
        memcpy(G.conn_error, p, (size_t)n);
        G.conn_error[n] = '\0';
        G.refused = true;
        log_line(TONE_BAD, G.conn_error);
        if (!G.ui && !G.quiet)
            say("server refused us: %s", G.conn_error);
        return;
    }
    case MSG_LOBBY:
        if (G.state != C_WAIT_SETUP || proto_decode_lobby(p, len, &G.lobby) < 0)
            anomaly("server", type);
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
    case MSG_PING:
        if (len == 4)
            send_dest(from, MSG_PONG, p, len);
        return;
    case MSG_PONG:
        if (len == 4)
            rtt_sample(&G.rtt[from], get_u32(p));
        return;
    case MSG_VOICE:
        on_voice(from, p, len);
        return;
    case MSG_LINE: { /* 5.10: shown only while we are on a line with the sender, else dropped */
        char text[LINE_TEXT_MAX + 1], shown[UI_LOG_LEN];
        if (G.state != C_RUNNING || G.world.line[G.me] != from || proto_decode_line(p, len, text, sizeof text) < 0)
            return;
        snprintf(shown, sizeof shown, "[密線] %c %s：%s", 'A' + from, G.setup.name[from], text);
        log_line(TONE_LINE, shown);
        llm_heard(from, text);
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
        bool gone = released == rd;
        pthread_mutex_unlock(&G.mx);
        if (gone) {
            free(rd);
            released = NULL;
            break;
        }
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
    if (G.pending[i].fd < 0 && G.pending[i].promoted_to >= 0) { /* came in the same read as its HELLO */
        on_peer_message(G.pending[i].promoted_to, type, p, len);
        return;
    }
    if (type != MSG_HELLO || len != 2 || G.pending[i].id >= 0) {
        anomaly("unidentified peer", type);
        return;
    }
    G.pending[i].id = p[0];
    G.pending[i].epoch = p[1];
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
            G.pending[i].promoted_to = -1;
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
    G.rtt[p] = -1;
    check_mesh(); /* while meshing, the server must know this link is gone */
    /* 5.7: we keep waiting on p; the server queries everyone and announces its offline tick */
}

void net_loop(void)
{
    int64_t last_hb = 0;
    while (!G.quit && !G.net_stop) {
        if (released) { /* closed outside any pump() (promote_pending from on_setup) */
            free(released);
            released = NULL;
        }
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
        if (G.listen_fd >= 0)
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
        int rec_fd = G.voice_rec_fd; /* our microphone (voice line), read here like a socket */
        if (rec_fd >= 0) {
            FD_SET(rec_fd, &rs);
            if (rec_fd > maxfd)
                maxfd = rec_fd;
        }
        struct timeval tv = {0, 100 * 1000};
        if (select(maxfd + 1, &rs, NULL, NULL, &tv) < 0) {
            if (errno == EINTR)
                continue;
            perror("select");
            break;
        }

        if (rec_fd >= 0 && FD_ISSET(rec_fd, &rs)) {
            pthread_mutex_lock(&G.mx);
            if (G.voice_rec_fd == rec_fd)
                voice_read();
            pthread_mutex_unlock(&G.mx);
        }
        if (G.listen_fd >= 0 && FD_ISSET(G.listen_fd, &rs)) {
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
            heartbeat();
            last_hb = now;
        }
        pthread_mutex_lock(&G.mx);
        if (G.state == C_RUNNING && G.test_cut_at >= 0 && G.cur_tick >= G.test_cut_at && G.test_cut_peer < 0) {
            /* test hook for the backup relay: this one link goes down for good, both of us stay */
            G.test_cut_peer = G.me == 0 ? 1 : 0;
            if (G.peer_fd[G.test_cut_peer] >= 0)
                close_peer(G.test_cut_peer, "test: link cut");
        }
        voice_tick();
        if (G.state == C_MESHING && now - G.last_dial >= REDIAL_MS) {
            for (int j = G.me + 1; j < G.n; j++)
                if (G.peer_fd[j] < 0)
                    dial_peer(j);
            G.last_dial = now_ms();
            promote_pending();
            check_mesh();
        }
        if (G.state >= C_MESHING && G.state < C_ENDED && now - G.last_ping >= PING_MS) {
            uint32_t t = (uint32_t)now;
            uint8_t b[4] = {(uint8_t)(t >> 24), (uint8_t)(t >> 16), (uint8_t)(t >> 8), (uint8_t)t};
            for (int k = 0; k < G.n; k++)
                if (k != G.me && G.peer_fd[k] >= 0)
                    send_dest(k, MSG_PING, b, 4);
            G.last_ping = now;
        }
        if (!G.ui && G.tick_done && (G.end_received || !G.server_alive || now - G.done_at > END_WAIT_MS))
            G.quit = true; /* with a UI, the player leaves the final screen with q */
        pthread_cond_broadcast(&G.cv);
        pthread_mutex_unlock(&G.mx);
    }
    if (released) {
        free(released);
        released = NULL;
    }
}


void *net_main(void *arg)
{
    (void)arg;
    net_loop();
    ui_quit();
    return NULL;
}
