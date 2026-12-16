/* ui_bridge.c - the ui.h side of the client: snapshots out, commands in */
#include "client.h"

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
        ui_display_name(s->name[k], sizeof s->name[k], G.setup.name[k], &G.map, k);
    s->waiting_on = G.waiting_on;
    s->desync = G.desync;
    s->server_alive = G.server_alive;
    s->peers_up = 0;
    for (int k = 0; k < G.n; k++)
        s->peers_up += k != G.me && G.peer_fd[k] >= 0;
    for (int k = 0; k < MAX_P; k++)
        s->rtt[k] = k < G.n && k != G.me && G.peer_fd[k] >= 0 ? G.rtt[k] : -1;
    s->server_rtt = G.server_alive ? G.server_rtt : -1;
    s->relayed = G.relayed;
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
    s->no_fog = G.world.eliminated[G.me];
    memcpy(s->ev, G.ring, sizeof s->ev);
    s->ev_seq = G.ev_seq;
    s->ev_epoch = G.ev_epoch;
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
    s->nroute = 0;
    for (int i = 0; i < UI_ROUTES; i++)
        if (G.route[i].used) {
            s->route[s->nroute].at = (int8_t)G.route[i].at;
            s->route[s->nroute].dest = (int8_t)G.route[i].dest;
            s->route[s->nroute].count = (int16_t)G.route[i].count;
            s->nroute++;
        }
    s->lobby_seats = G.lobby.seats;
    s->lobby_n = G.lobby.n;
    s->lobby_preset = G.lobby.preset;
    s->lobby_ticks = G.lobby.match_ticks;
    s->lobby_map = G.lobby.map;
    s->lobby_map_max = G.lobby.map_max;
    for (int k = 0; k < G.lobby.n && k < MAX_P; k++) {
        /* on a historical map a computer player's famous name depends on the capital it gets at the start */
        if (G.lobby.nnations > 0 && strncmp(G.lobby.name[k], "bot", 3) == 0)
            snprintf(s->lobby_name[k], sizeof s->lobby_name[k], "電腦");
        else
            ui_display_name(s->lobby_name[k], sizeof s->lobby_name[k], G.lobby.name[k], NULL, k);
        s->lobby_pick[k] = G.lobby.pick[k];
    }
    s->lobby_nnations = G.lobby.nnations;
    for (int k = 0; k < G.lobby.nnations && k < MAX_P; k++) {
        s->lobby_nation_digit[k] = G.lobby.nation_digit[k];
        memcpy(s->lobby_nation[k], G.lobby.nation[k], sizeof s->lobby_nation[k]);
    }
    s->need_login = G.login && !G.net_started;
    s->connecting = G.connecting;
    snprintf(s->conn_error, sizeof s->conn_error, "%s", G.conn_error);
    snprintf(s->def_name, sizeof s->def_name, "%s", G.name);
    snprintf(s->def_server, sizeof s->def_server, "%s:%u", G.server_host, (unsigned)G.server_port);
    s->can_replay = G.tick_done && G.rec && !G.rec_failed;
    s->local_replay = false;
    s->replay_ticks = G.params.match_ticks;
    s->voice_on = G.voice_rec_pid > 0;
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
    bool ok = G.state == C_RUNNING && !G.world.eliminated[G.me] && queue_route(from, count, dest);
    pthread_mutex_unlock(&G.mx);
    return ok;
}

bool ui_queue_join(int region, int leader)
{
    pthread_mutex_lock(&G.mx);
    int size;
    if (G.state != C_RUNNING || G.world.eliminated[G.me] || leader == G.me || leader >= G.n)
        leader = NO_PLAYER;
    else if (leader < 0)
        leader = strongest_other(region, G.me, &size);
    if (leader >= 0)
        queue_join(leader, region);
    pthread_mutex_unlock(&G.mx);
    return leader >= 0;
}

void ui_queue_defect(void)
{
    pthread_mutex_lock(&G.mx);
    if (G.state == C_RUNNING && !G.world.eliminated[G.me]) {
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
    if (G.state == C_RUNNING && !G.world.eliminated[G.me] && player >= 0 && player < G.n && player != G.me) {
        Cmd c;
        memset(&c, 0, sizeof c);
        c.op = CMD_ALLOW;
        c.u.allow.add = 1; /* R4.8: grants a request; a pact ends only by defecting */
        c.u.allow.player = (uint8_t)player;
        queue_cmd(&c);
    }
    pthread_mutex_unlock(&G.mx);
}

void ui_call(int player)
{
    pthread_mutex_lock(&G.mx);
    if (G.state == C_RUNNING && !G.world.eliminated[G.me] && player >= 0 && player < G.n && player != G.me) {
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
    snprintf(shown, sizeof shown, "[密函] 你 → %s：%s", pn(peer), text);
    log_line(TONE_LINE, shown);
    return true;
}

bool ui_use_watch(int region)
{
    pthread_mutex_lock(&G.mx);
    bool ok = !G.world.eliminated[G.me] && region >= 0 && region < G.map.n && queue_card(CARD_WATCH, region, 0);
    pthread_mutex_unlock(&G.mx);
    return ok;
}

bool ui_use_tap(int a, int b)
{
    pthread_mutex_lock(&G.mx);
    bool ok = !G.world.eliminated[G.me] && a >= 0 && b >= 0 && a < G.n && b < G.n && a != b && queue_card(CARD_TAP, a, b);
    pthread_mutex_unlock(&G.mx);
    return ok;
}

bool ui_voice(void)
{
    pthread_mutex_lock(&G.mx);
    bool ok = voice_toggle();
    pthread_mutex_unlock(&G.mx);
    return ok;
}

void ui_pick_nation(int digit)
{
    pthread_mutex_lock(&G.mx);
    if (G.state == C_WAIT_SETUP && digit >= 0 && digit <= MAX_P) {
        uint8_t d = (uint8_t)digit;
        send_server(MSG_PICK_NATION, &d, 1);
    }
    pthread_mutex_unlock(&G.mx);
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
