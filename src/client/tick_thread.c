/* tick_thread.c - tick thread: pace ticks, send our commands, wait, step the engine (5.2, 5.11) */
#include "client.h"

/* ---------- tick thread ---------- */

/* Queue a move (R3.2). Only the starting region and count go out now; the destination is
 * hidden behind SHA-256(dest || nonce || id) until the arrival tick (R3.5, 5.5). Caller holds G.mx. */
bool queue_move(int from, int count, int dest)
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
    G.reveal[slot].from = (uint8_t)from;
    G.reveal[slot].delivered = false;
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

/* 遠征: march to a castle that is not a neighbour one leg at a time through our own castles. Each leg is
 * an ordinary march (R3.2, 〔行軍時間〕 each), public as any departure; only the last one's target matters. */
bool queue_route(int from, int count, int dest)
{
    if (from < 0 || from >= G.map.n || dest < 0 || dest >= G.map.n || from == dest)
        return false;
    if (map_adjacent(&G.map, from, dest))
        return queue_move(from, count, dest);
    uint8_t path[MAX_R];
    int slot = -1;
    for (int i = 0; i < UI_ROUTES && slot < 0; i++)
        if (!G.route[i].used)
            slot = i;
    if (slot < 0 || engine_route(&G.world, &G.map, G.me, from, dest, path, MAX_R) < 2)
        return false;
    uint16_t id = G.next_depart_id;
    if (!queue_move(from, count, path[0]))
        return false;
    G.route[slot].used = true;
    G.route[slot].leg = id;
    G.route[slot].lands = -1;
    G.route[slot].at = path[0];
    G.route[slot].dest = (uint8_t)dest;
    G.route[slot].count = (uint16_t)count;
    return true;
}

/* After tick t ran: legs that landed go on, finding the way again from where they are. */
static void routes_after_step(int32_t t)
{
    for (int i = 0; i < UI_ROUTES; i++) {
        if (!G.route[i].used)
            continue;
        if (G.route[i].lands < 0) {
            for (int j = 0; j < MAX_MARCH; j++)
                if (G.reveal[j].used && G.reveal[j].id == G.route[i].leg && G.reveal[j].reveal_tick >= 0)
                    G.route[i].lands = G.reveal[j].reveal_tick;
            continue;
        }
        if (t < G.route[i].lands)
            continue;
        int at = G.route[i].at, dest = G.route[i].dest;
        int have = G.world.region[at].units[G.me];
        char a[REGION_NAME_LEN], d[REGION_NAME_LEN];
        region_name(at, a);
        region_name(dest, d);
        G.route[i].used = false;
        if (have <= 0 || G.world.region[at].owner != G.me || G.world.eliminated[G.me])
            continue; /* lost on the way, or turned back home (R3.5): the order ends */
        int n = G.route[i].count < have ? G.route[i].count : have;
        uint8_t path[MAX_R];
        if (engine_route(&G.world, &G.map, G.me, at, dest, path, MAX_R) < 1) {
            char line[UI_LOG_LEN];
            snprintf(line, sizeof line, "往 %s 的路斷了，人馬停在 %s", d, a);
            log_line(TONE_ALERT, line);
            continue;
        }
        queue_route(at, n, dest); /* finds the way again: another road if the old one is cut */
    }
}

void region_name(int r, char out[REGION_NAME_LEN])
{
    map_region_name(&G.map, r, out);
}

/* A player's name as the log shows it (reads G.setup, which is fixed once the match starts). Two rotating buffers per thread: one line may name two. */
const char *pn(int k)
{
    static _Thread_local char buf[2][NAME_LEN + 1];
    static _Thread_local int i;
    i ^= 1;
    if (k < 0 || k >= G.n)
        return "?";
    if (G.map.hq[k] < G.map.n && G.map.nation[G.map.hq[k]][0]) /* historical maps: the 勢力 (秦, 益州) names the player */
        return G.map.nation[G.map.hq[k]];
    ui_display_name(buf[i], sizeof buf[i], G.setup.name[k], &G.map, k);
    return buf[i];
}

/* Turn this tick's events into log lines, keeping only what this player may know (R6.2).
 * `before` and `after` are the views at the start and end of the tick: a fight we lost
 * our units in still happened in sight. Caller holds G.mx. */
static void log_events(const Events *ev, const View *before, const View *after)
{
    char line[UI_LOG_LEN], rn[REGION_NAME_LEN];
    for (int i = 0; i < ev->n; i++) {
        const Event *e = &ev->ev[i];
        bool seen = e->region >= 0 && (before->visible[e->region] || after->visible[e->region]);
        const char *who = pn(e->a);
        if (e->region >= 0)
            region_name(e->region, rn);
        int tone = TONE_PLAIN;
        line[0] = '\0';
        switch (e->type) {
        case EV_FIGHT:
            if (!seen)
                break;
            tone = TONE_BAD;
            if (e->a >= 0)
                snprintf(line, sizeof line, "交火 %s：%s 勝，戰功 +%d.%02d", rn, who, e->value / CENTI, e->value % CENTI);
            else
                snprintf(line, sizeof line, "交火 %s：同歸於盡", rn);
            break;
        case EV_CAPTURE: /* territory ownership is public */
            tone = e->a == G.me ? TONE_GOOD : TONE_PLAIN;
            if (e->a == G.me && e->value == 1)
                snprintf(line, sizeof line, "你佔領了城池 %s（獲得 1 張情報卡）", rn);
            else
                snprintf(line, sizeof line, "%s 佔領了城池 %s", who, rn);
            break;
        case EV_ELIMINATED:
            tone = TONE_BAD;
            snprintf(line, sizeof line, "%s 全軍覆沒，就此覆滅（轉為觀戰）", who);
            break;
        case EV_REFILL:
            if (e->a == G.me)
                snprintf(line, sizeof line, "城池徵兵 +1（%s）", rn);
            break;
        case EV_ENDGAME:
            tone = TONE_BAD;
            snprintf(line, sizeof line, "收網開始！得分加倍");
            break;
        case EV_DEPART:
            if (seen && e->a != G.me)
                snprintf(line, sizeof line, "%s 從 %s 出發 %d 人，目的地不明", who, rn, e->value);
            break;
        case EV_ARRIVE:
            if (seen && e->a != G.me)
                snprintf(line, sizeof line, "%s 抵達 %s（%d 人）", who, rn, e->value);
            break;
        case EV_JOIN:
            if (!seen && e->a != G.me && e->b != G.me)
                break;
            tone = e->a == G.me || e->b == G.me ? TONE_GOOD : TONE_PLAIN;
            if (e->value)
                snprintf(line, sizeof line, "%s 投入 %s 的盟軍（%s）", who, pn(e->b), rn);
            else
                snprintf(line, sizeof line, "%s 不許 %s 結盟（%s）", pn(e->b), who, rn);
            break;
        case EV_DEFECT:
            if (!seen && e->a != G.me && e->b != G.me)
                break;
            tone = TONE_BAD;
            snprintf(line, sizeof line, "%s 倒戈！在 %s 背盟", who, rn);
            break;
        case EV_LEADER:
            if (seen)
                snprintf(line, sizeof line, "%s 的盟軍改由 %s 為盟主", rn, who);
            break;
        case EV_LINE_OPEN: /* who talks to whom is public (R6.2) */
            tone = e->a == G.me || e->b == G.me ? TONE_LINE : TONE_PLAIN;
            snprintf(line, sizeof line, "%s 遣密使與 %s 往來", who, pn(e->b));
            break;
        case EV_LINE_BUSY:
            if (e->a == G.me)
                snprintf(line, sizeof line, "%s 忙線中", pn(e->b));
            break;
        case EV_LINE_CLOSE:
            tone = e->a == G.me || e->b == G.me ? TONE_LINE : TONE_PLAIN;
            snprintf(line, sizeof line, "%s 召回與 %s 往來的密使", who, pn(e->b));
            break;
        case EV_CARD_USED: /* R6.2: public, kind hidden */
            snprintf(line, sizeof line, "%s 用了一張情報卡", who);
            break;
        case EV_ASK: /* R4.8: only the two of them hear of a request */
            if (e->a != G.me && e->b != G.me)
                break;
            tone = e->value ? TONE_GOOD : TONE_PLAIN;
            if (e->value && e->b == G.me)
                snprintf(line, sizeof line, "%s 求與你結盟（%s）：按「結盟」准許", who, rn);
            else if (e->value)
                snprintf(line, sizeof line, "已向 %s 求盟（%s），等他准許", pn(e->b), rn);
            else if (e->b == G.me)
                snprintf(line, sizeof line, "%s 的求盟已失效", who);
            else
                snprintf(line, sizeof line, "向 %s 的求盟已失效：沒准之前仍是敵軍", pn(e->b));
            break;
        case EV_HQ_BLOCKED: /* R2.10: the marcher and the HQ's owner hear of it */
            if (e->a == G.me) {
                tone = TONE_ALERT;
                snprintf(line, sizeof line, "%s 的主城還在開局保護中，人馬退回出發地", pn(e->b));
            } else if (e->b == G.me) {
                tone = TONE_GOOD;
                snprintf(line, sizeof line, "%s 的人馬被你主城的開局保護擋回", who);
            }
            break;
        case EV_REVEAL_FAIL:
            if (e->a == G.me) {
                tone = TONE_ALERT;
                snprintf(line, sizeof line, "揭曉失敗，人馬退回 %s", rn);
            }
            break;
        default:
            break;
        }
        if (line[0])
            log_line(tone, line);
    }
}

/* R6.4: hang up after 〔閒置時間〕 without a word. Done by sending the ordinary hang-up
 * command, so every client sees the line close on the same tick. Tick thread. */
static void line_idle_check(void)
{
    pthread_mutex_lock(&G.mx);
    int peer = G.world.line[G.me];
    int64_t now = now_ms();
    if (peer != G.line_seen) {
        G.line_seen = peer;
        G.line_last = now; /* a new call starts the idle clock */
    }
    if (peer >= 0 && now - G.line_last > (int64_t)G.params.idle_ticks * TICK_MS) {
        Cmd c;
        memset(&c, 0, sizeof c);
        c.op = CMD_LINE;
        c.u.line.open = 0;
        c.u.line.peer = (uint8_t)peer;
        queue_cmd(&c);
        G.line_last = now;
    }
    pthread_mutex_unlock(&G.mx);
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
        if (out[n].op == CMD_CARD && G.ncard_q > 0)
            card_sent(exec);
        n++;
    }
    G.nqueue = 0;
    G.ncard_q = 0;
    pthread_mutex_unlock(&G.mx);
    return n;
}

void *tick_main(void *arg)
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
        pthread_mutex_lock(&G.mx);
        int32_t back = G.rejoin_at; /* 0 unless we are rejoining */
        pthread_mutex_unlock(&G.mx);

        /* 1. our commands for t + delay: keep, send to every peer, copy to the server
         *    (a returning player has nothing to say before the tick it is back on) */
        if (t + delay < end && t + delay >= back) {
            Cmd mine[MAX_CMDS];
            pthread_mutex_lock(&G.mx);
            bool builtin = (G.bot || G.autoplay) && !llm_in_charge();
            pthread_mutex_unlock(&G.mx);
            if (builtin)
                bot_think();
            line_idle_check();
            uint8_t nm = drain_commands(t + delay, mine);
            int len = proto_encode_tick(buf, sizeof buf, (uint32_t)(t + delay), mine, nm);
            pthread_mutex_lock(&G.mx);
            store_cmds(G.me, (uint32_t)(t + delay), mine, nm);
            pthread_mutex_unlock(&G.mx);
            if (t == G.test_drop_at) {
                /* Test hook for 5.7's partial delivery: this tick reaches only the even-numbered
                 * peers and never the server, then we vanish without a goodbye. */
                for (int p = 0; p < G.n; p += 2)
                    if (p != G.me)
                        send_dest(p, MSG_TICK_CMDS, buf, (uint16_t)len);
                say("test: dropping out at tick %d after a partial send", t);
                _exit(3);
            }
            for (int p = 0; p < G.n; p++)
                if (p != G.me)
                    send_dest(p, MSG_TICK_CMDS, buf, (uint16_t)len);
            send_server(MSG_CMD_COPY, buf, (uint16_t)len);
        }

        /* 2. wait for everyone's tick-t commands; before our return they come from the server's log */
        pthread_mutex_lock(&G.mx);
        resync_apply(); /* a correct world arrived after a desync (5.8): take it before tick t */
        bool from_log = t < G.rejoin_at;
        while (from_log && !G.quit && !G.net_stop && cmdlog_input(G.hist, &G.world, t, &in) >= 0) {
            struct timeval tv;
            gettimeofday(&tv, NULL);
            struct timespec ts = {tv.tv_sec + 1, (long)tv.tv_usec * 1000};
            pthread_cond_timedwait(&G.cv, &G.mx, &ts);
        }
        int64_t wait_from = now_ms();
        uint32_t stall_said = 0; /* players reported for this tick: each one once (a relay may fill one gap) */
        int who;
        while (!from_log && (who = missing_for(t)) >= 0 && !G.quit && !G.net_stop) {
            G.waiting_on = now_ms() - wait_from > TICK_MS ? who : -1;
            struct timeval tv;
            gettimeofday(&tv, NULL);
            struct timespec ts = {tv.tv_sec, (long)tv.tv_usec * 1000 + 50 * 1000000L};
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&G.cv, &G.mx, &ts);
            if (!((stall_said >> who) & 1) && now_ms() - wait_from > G.params.stall_report_ms) {
                say("tick %d: waiting for player %d (%s), reporting a stall", t, who, G.setup.name[who]);
                uint8_t sb[8];
                int sl = proto_encode_stall(sb, sizeof sb, (uint8_t)who, (uint32_t)t);
                send_server(MSG_STALL_REPORT, sb, (uint16_t)sl); /* 5.7 step 1 */
                stall_said |= 1u << who;
            }
        }
        if (G.quit || G.net_stop) {
            pthread_mutex_unlock(&G.mx);
            if (G.net_stop)
                return NULL;
            break;
        }

        /* 3. advance the world */
        if (!from_log) { /* from the log, cmdlog_input has built `in` already */
            memset(&in, 0, sizeof in);
            for (int p = 0; p < G.n; p++) {
                if (t >= delay && counts(p, t)) { /* R7.4: empty while offline */
                    int slot = (int)(t % WINDOW);
                    in.ncmd[p] = G.ncmd[slot][p];
                    memcpy(in.cmd[p], G.cmds[slot][p], in.ncmd[p] * sizeof(Cmd));
                }
                in.went_offline[p] = t == G.offline_from[p]; /* the same tick on every client */
                in.went_online[p] = t == G.online_from[p];
            }
        }
        G.waiting_on = -1;
        View before, after;
        make_view(&G.world, &G.map, G.me, &before);
        apply_watch(&before, t);
        if (G.rec && !G.rec_failed && pb_record(G.rec, t, &in) < 0)
            G.rec_failed = true;
        G.in_hist[t % WINDOW] = in; /* for a resync (5.8): the ticks since a bad fingerprint are run again */
        G.in_tick[t % WINDOW] = t;
        engine_step(&G.world, &G.map, &G.params, &in, &ev);
        if (t == G.test_corrupt_at)
            G.world.score[G.me] += 1; /* test hook: our world goes wrong by 0.01 point */
        for (int p = 0; p < G.n; p++)
            if (in.went_online[p] && G.offline_from[p] < t)
                G.offline_from[p] = INT32_MAX; /* back now: its old drop is spent; a new one gets a new tick */
        ui_ring_push(G.ring, &G.ev_seq, &ev, t);
        ui_stats_feed(&G.stats, &G.world, &ev, G.n);
        make_view(&G.world, &G.map, G.me, &after);
        apply_watch(&after, t);
        if (t >= G.catchup_to) /* not the whole history while catching up */
            log_events(&ev, &before, &after);
        if (!from_log) {
            intel_after_step(t, &ev);
            routes_after_step(t);
        }
        G.cur_tick = t + 1;
        if (G.rejoining && !G.ready_sent && G.cur_tick >= G.catchup_to) {
            send_server(MSG_REJOIN_READY, NULL, 0);
            G.ready_sent = true;
            say("caught up at tick %d; waiting for the server to schedule our return", G.cur_tick);
        }
        fp = world_fingerprint(&G.world);
        int64_t my_score = G.world.score[G.me];
        int my_units = engine_total_units(&G.world, G.me);
        int fights = 0;
        for (int i = 0; i < ev.n; i++) {
            fights += ev.ev[i].type == EV_FIGHT;
            G.stat_joins += ev.ev[i].type == EV_JOIN;
            G.stat_defects += ev.ev[i].type == EV_DEFECT;
            G.stat_lines += ev.ev[i].type == EV_LINE_OPEN;
        }
        G.stat_fights += fights;
        pthread_mutex_unlock(&G.mx);

        if (!from_log && (t + 1) % G.params.reconcile_ticks == 0) { /* 5.8 */
            pthread_mutex_lock(&G.mx);
            resync_keep(t + 1);
            pthread_mutex_unlock(&G.mx);
            int len = proto_encode_tick_fp(buf, sizeof buf, (uint32_t)(t + 1), fp);
            send_server(MSG_FINGERPRINT, buf, (uint16_t)len);
        }
        if (!G.quiet && !G.ui && (t + 1) % TICKS_PER_SEC == 0)
            say("tick %d/%d | fp %016llx | score %lld.%02lld | units %d", t + 1, end, (unsigned long long)fp,
                (long long)(my_score / CENTI), (long long)(my_score % CENTI), my_units);
        pthread_mutex_lock(&G.mx);
        bool over = engine_match_over(&G.world, &G.params);
        pthread_mutex_unlock(&G.mx);
        if (over)
            break;
    }

    int len = proto_encode_tick_fp(buf, sizeof buf, (uint32_t)G.cur_tick, fp);
    send_server(MSG_RESULT, buf, (uint16_t)len);
    pthread_mutex_lock(&G.mx);
    say("finished at tick %d, fingerprint %016llx, score %lld.%02lld, fights %d joins %d defects %d lines %d cards %d intel %d voice %d/%d",
        G.cur_tick, (unsigned long long)fp, (long long)(G.world.score[G.me] / CENTI),
        (long long)(G.world.score[G.me] % CENTI), G.stat_fights, G.stat_joins, G.stat_defects, G.stat_lines,
        G.stat_cards, G.stat_intel, G.voice_sent, G.voice_heard);
    set_state(C_ENDED);
    G.tick_done = true;
    G.done_at = now_ms();
    pthread_mutex_unlock(&G.mx);
    return NULL;
}
