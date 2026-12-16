/* playback.c - a recorded match through the engine again (see playback.h) */
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cmdlog.h"
#include "net.h"
#include "playback.h"

static const int speeds_x4[] = {1, 2, 4, 8, 16, 32, 64}; /* playback speed x 4: 0.25x .. 16x */
#define NSPEED ((int)(sizeof speeds_x4 / sizeof speeds_x4[0]))
#define RING_NEAR 8 /* while seeking, only the last ticks before the target feed the event ring */

struct Playback {
    int nplayers;
    uint64_t seed;
    Map map;
    Params params;
    int32_t ticks;                   /* match length in ticks */
    char name[MAX_P][NAME_LEN + 1];
    CmdLog *hist;                    /* every player's commands, with offline/online marks */
    World world;
    int32_t gap_tick, gap_player;    /* first missing record, -1 if none */

    /* interactive */
    bool paused, fog;
    int speed;                       /* index into speeds_x4 */
    int focus;                       /* player whose side panel / view is shown */
    int64_t last_ms, carry_ms;       /* wall time not yet turned into ticks */
    int32_t seek_to;                 /* -1, or a tick to jump to */
    char log[UI_LOG_LINES][UI_LOG_LEN];
    int tone[UI_LOG_LINES];
    int nlog;
    UiEvent ring[UI_EV_RING];
    uint32_t ev_seq, ev_epoch;
    UiStats stats;
    bool live;                       /* zh-replay --watch: the log is still growing */
};

Playback *pb_new(const Map *m, const Params *p, uint64_t seed, int nplayers)
{
    if (nplayers < 1 || nplayers > MAX_P || p->match_ticks <= 0)
        return NULL;
    Playback *pb = calloc(1, sizeof *pb);
    if (!pb)
        return NULL;
    pb->nplayers = nplayers;
    pb->seed = seed;
    pb->map = *m;
    pb->params = *p;
    pb->ticks = p->match_ticks;
    pb->hist = cmdlog_new(nplayers, pb->ticks, p->cmd_delay);
    if (!pb->hist) {
        pb_free(pb);
        return NULL;
    }
    for (int k = 0; k < MAX_P; k++)
        snprintf(pb->name[k], sizeof pb->name[k], "%c", 'A' + k);
    pb->speed = 2;
    pb->seek_to = -1;
    pb_restart(pb);
    return pb;
}

void pb_free(Playback *pb)
{
    if (!pb)
        return;
    cmdlog_free(pb->hist);
    free(pb);
}

/* Famous people of each era, by the capital a computer player starts from (the HQ's map label). */
static const char *const era_people[][2] = {
    /* 戰國 (合縱, about 300 BC) */
    {"秦", "秦昭襄王"}, {"齊", "齊湣王"}, {"楚", "楚懷王"}, {"趙", "趙武靈王"}, {"燕", "燕昭王"}, {"魏", "魏襄王"},
    {"韓", "韓襄王"},
    /* 三國 (赤壁, 208) */
    {"魏", "曹操"}, {"吳", "孫權"}, {"蜀", "劉備"}, {"益州", "劉璋"}, {"西涼", "馬騰"}, {"漢中", "張魯"},
    {"遼東", "公孫康"},
    /* 春秋 (會盟): the best-known lord of each state, not all of one year */
    {"晉", "晉文公"}, {"齊", "齊桓公"}, {"楚", "楚莊王"}, {"秦", "秦穆公"}, {"吳", "吳王闔閭"}, {"越", "越王勾踐"},
    {"宋", "宋襄公"}, {"鄭", "鄭莊公"},
    /* 楚漢 (鴻門) */
    {"楚", "項羽"}, {"漢", "劉邦"}, {"趙", "趙歇"}, {"齊", "田榮"}, {"燕", "臧荼"}, {"雍", "章邯"}, {"塞", "司馬欣"},
    {"翟", "董翳"},
};

/* Which block of era_people a map uses: the same capital (秦, 楚 ...) has a different hero in each era. */
static int era_of(const Map *m)
{
    if (!m || !m->title[0])
        return -1;
    if (strstr(m->title, "三國"))
        return 1;
    if (strstr(m->title, "春秋"))
        return 2;
    if (strstr(m->title, "楚漢"))
        return 3;
    return 0; /* 戰國七雄 */
}

void ui_display_name(char *dst, size_t n, const char *raw, const Map *m, int k)
{
    static const char *const strategist[] = {"蘇秦", "張儀", "孫臏", "龐涓", "樂毅", "白起", "廉頗", "田單"};
    static const int era_start[] = {0, 7, 14, 22, 30};
    int id = 0, len = 0;
    if (strncmp(raw, "bot", 3) != 0 || sscanf(raw + 3, "%d%n", &id, &len) != 1 || raw[3 + len] != '\0' || id <= 0) {
        snprintf(dst, n, "%s", raw);
        return;
    }
    int era = era_of(m);
    if (era >= 0 && k >= 0 && k < MAX_P && m->hq[k] < m->n) {
        const char *cap = map_faction(m, k); /* the 勢力: 秦, 益州 ... */
        for (int i = era_start[era]; i < era_start[era + 1]; i++)
            if (strcmp(era_people[i][0], cap) == 0) {
                snprintf(dst, n, "%s", era_people[i][1]);
                return;
            }
    }
    snprintf(dst, n, "%s", strategist[(id - 1) % 8]);
}

void pb_set_name(Playback *pb, int k, const char *name)
{
    if (k >= 0 && k < MAX_P)
        ui_display_name(pb->name[k], sizeof pb->name[k], name, &pb->map, k);
}

int pb_set_cmds(Playback *pb, int32_t t, int player, const Cmd *cmds, int n)
{
    return cmdlog_set_cmds(pb->hist, t, player, cmds, n);
}

void pb_set_offline(Playback *pb, int player, int32_t t) { cmdlog_set_offline(pb->hist, player, t); }
void pb_set_online(Playback *pb, int player, int32_t t) { cmdlog_set_online(pb->hist, player, t); }

int pb_add_record(Playback *pb, uint32_t tick, uint8_t player, const uint8_t *payload, uint16_t len)
{
    return cmdlog_add_record(pb->hist, tick, player, payload, len);
}

int pb_record(Playback *pb, int32_t t, const TickInput *in)
{
    for (int p = 0; p < pb->nplayers; p++) {
        if (in->went_offline[p])
            pb_set_offline(pb, p, t);
        if (in->went_online[p])
            pb_set_online(pb, p, t);
        if (pb_set_cmds(pb, t, p, in->cmd[p], in->ncmd[p]) < 0)
            return -1;
    }
    return 0;
}

void pb_set_live(Playback *pb, bool live) { pb->live = live; }

/* ---------- running it ---------- */

/* Live: is every input of the next tick in? */
static bool input_ready(Playback *pb)
{
    static TickInput in;
    return cmdlog_input(pb->hist, &pb->world, pb->world.tick, &in) < 0;
}

/* The input of tick t, built exactly the way client.c builds it in tick_main (common/cmdlog). */
static void tick_input(Playback *pb, int32_t t, TickInput *in)
{
    int p = cmdlog_input(pb->hist, &pb->world, t, in);
    if (p >= 0 && pb->gap_tick < 0) { /* a live client would have waited here forever */
        pb->gap_tick = t;
        pb->gap_player = p;
    }
}

void pb_step(Playback *pb, Events *ev)
{
    static TickInput in;
    tick_input(pb, pb->world.tick, &in);
    engine_step(&pb->world, &pb->map, &pb->params, &in, ev);
    ui_stats_feed(&pb->stats, &pb->world, ev, pb->nplayers);
}

void pb_restart(Playback *pb)
{
    engine_init(&pb->world, &pb->map, &pb->params, pb->seed);
    pb->gap_tick = pb->gap_player = -1;
    ui_stats_reset(&pb->stats);
    pb->ev_epoch++;
}

const World *pb_world(const Playback *pb) { return &pb->world; }
const Map *pb_map(const Playback *pb) { return &pb->map; }
int32_t pb_ticks(const Playback *pb) { return pb->ticks; }
bool pb_over(const Playback *pb) { return engine_match_over(&pb->world, &pb->params); }
int pb_players(const Playback *pb) { return pb->nplayers; }
bool pb_mark(const Playback *pb, int player, int32_t t, bool online) { return cmdlog_mark(pb->hist, player, t, online); }
bool pb_was_offline(const Playback *pb, int player) { return cmdlog_was_offline(pb->hist, player); }

bool pb_gap(const Playback *pb, int32_t *tick, int *player)
{
    if (pb->gap_tick < 0)
        return false;
    *tick = pb->gap_tick;
    *player = pb->gap_player;
    return true;
}

/* ---------- interactive ---------- */

void pb_say(Playback *pb, int tone, const char *fmt, ...)
{
    if (pb->nlog == UI_LOG_LINES) {
        memmove(pb->log[0], pb->log[1], sizeof pb->log[0] * (UI_LOG_LINES - 1));
        memmove(pb->tone, pb->tone + 1, sizeof pb->tone[0] * (UI_LOG_LINES - 1));
        pb->nlog--;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(pb->log[pb->nlog], UI_LOG_LEN, fmt, ap);
    va_end(ap);
    pb->tone[pb->nlog++] = tone;
}

static void rname(const Playback *pb, int r, char out[REGION_NAME_LEN])
{
    if (r < 0 || r >= pb->map.n)
        snprintf(out, REGION_NAME_LEN, "?");
    else
        map_region_name(&pb->map, r, out);
}

/* What happened this tick, as a spectator sees it (no fog: this is the record). */
static void log_events(Playback *pb, const Events *ev, int32_t tick)
{
    char rn[REGION_NAME_LEN];
    for (int p = 0; p < pb->nplayers; p++) {
        if (cmdlog_mark(pb->hist, p, tick, false))
            pb_say(pb, TONE_ALERT, "[%d] %c 斷線，從這拍起離線", tick, 'A' + p);
        if (cmdlog_mark(pb->hist, p, tick, true))
            pb_say(pb, TONE_GOOD, "[%d] %c 回到對局", tick, 'A' + p);
    }
    for (int i = 0; i < ev->n; i++) {
        const Event *e = &ev->ev[i];
        char a = e->a >= 0 ? (char)('A' + e->a) : '?', b = e->b >= 0 ? (char)('A' + e->b) : '?';
        rname(pb, e->region, rn);
        switch (e->type) {
        case EV_FIGHT:
            if (e->a >= 0)
                pb_say(pb, TONE_BAD, "[%d] 交火 %s：%c 勝，戰功 +%d.%02d", tick, rn, a, e->value / CENTI,
                       e->value % CENTI);
            else
                pb_say(pb, TONE_BAD, "[%d] 交火 %s：同歸於盡", tick, rn);
            break;
        case EV_CAPTURE: pb_say(pb, TONE_GOOD, "[%d] %c 佔領 %s", tick, a, rn); break;
        case EV_ELIMINATED: pb_say(pb, TONE_BAD, "[%d] %c 全軍覆沒，就此覆滅", tick, a); break;
        case EV_ENDGAME: pb_say(pb, TONE_BAD, "[%d] 收網開始，得分加倍", tick); break;
        case EV_REVEAL_FAIL: pb_say(pb, TONE_ALERT, "[%d] %c 揭曉失敗，退回 %s", tick, a, rn); break;
        case EV_JOIN:
            pb_say(pb, TONE_PLAIN, "[%d] %c %s %c 的盟軍（%s）", tick, a, e->value ? "投入" : "被拒於", b, rn);
            break;
        case EV_DEFECT: pb_say(pb, TONE_BAD, "[%d] %c 倒戈（%s）", tick, a, rn); break;
        case EV_LINE_OPEN: pb_say(pb, TONE_LINE, "[%d] %c 遣密使與 %c 往來", tick, a, b); break;
        case EV_LINE_CLOSE: pb_say(pb, TONE_LINE, "[%d] %c 召回與 %c 往來的密使", tick, a, b); break;
        case EV_ASK:
            pb_say(pb, TONE_PLAIN, e->value ? "[%d] %c 向 %c 求盟" : "[%d] %c 向 %c 的求盟失效", tick, a, b);
            break;
        case EV_HQ_BLOCKED: pb_say(pb, TONE_ALERT, "[%d] %c 被 %c 主城的開局保護擋回", tick, a, b); break;
        /* EV_INVALID_CMD is not logged: bots hit it all the time (their orders take effect two
         * ticks later, when the units may be gone), and it drowned the spectator's log. */
        default: break;
        }
    }
}

/* Move the world to tick `to`, from the start if it lies behind us. Logging only near the end. */
static void seek_now(Playback *pb, int32_t to)
{
    Events ev;
    if (to < 0)
        to = 0;
    if (to > pb->ticks)
        to = pb->ticks;
    if (to < pb->world.tick) {
        pb_restart(pb);
        pb->nlog = 0;
        pb_say(pb, TONE_NET, "倒轉到第 %d 拍", to);
    }
    while (pb->world.tick < to && !engine_match_over(&pb->world, &pb->params)) {
        int32_t t = pb->world.tick;
        if (pb->live && !input_ready(pb))
            break; /* a spectator is as far as the server's log: wait for more */
        pb_step(pb, &ev);
        /* live, every tick is news; a jump shows only its last ticks */
        if (pb->live || to - t <= UI_LOG_LINES)
            log_events(pb, &ev, t);
        if (pb->live || to - t <= RING_NEAR)
            ui_ring_push(pb->ring, &pb->ev_seq, &ev, t);
    }
}

void pb_seek(Playback *pb, int32_t to) { pb->seek_to = to < 0 ? 0 : to; }

bool pb_key(Playback *pb, int ch)
{
    int32_t ten_s = 10 * TICKS_PER_SEC;
    switch (ch) {
    case ' ': pb->paused = !pb->paused; return true;
    case '+': case '=': if (pb->speed < NSPEED - 1) pb->speed++; return true;
    case '-': case '_': if (pb->speed > 0) pb->speed--; return true;
    case '.': pb->paused = true; pb->seek_to = pb->world.tick + 1; return true;
    case ',': pb->paused = true; pb->seek_to = pb->world.tick > 0 ? pb->world.tick - 1 : 0; return true;
    case ']': pb->seek_to = pb->world.tick + ten_s; return true;
    case '[': pb->seek_to = pb->world.tick > ten_s ? pb->world.tick - ten_s : 0; return true;
    case 'v': pb->fog = !pb->fog; return true;
    case '\t': pb->focus = (pb->focus + 1) % pb->nplayers; return true;
    default: return false;
    }
}

void pb_snapshot(Playback *pb, UiSnapshot *s)
{
    int64_t now = now_ms();
    int64_t dt = pb->last_ms ? now - pb->last_ms : 0;
    pb->last_ms = now;
    if (pb->seek_to >= 0) {
        seek_now(pb, pb->seek_to);
        pb->seek_to = -1;
        pb->carry_ms = 0;
    } else if (pb->live && !pb->paused) {
        seek_now(pb, pb->ticks); /* as far as the log goes: the players' pace */
        pb->carry_ms = 0;
    } else if (!pb->paused && !engine_match_over(&pb->world, &pb->params)) {
        pb->carry_ms += dt * speeds_x4[pb->speed] / 4;
        int32_t n = (int32_t)(pb->carry_ms / TICK_MS);
        pb->carry_ms -= (int64_t)n * TICK_MS;
        seek_now(pb, pb->world.tick + n);
    }

    memset(s, 0, sizeof *s);
    s->phase = engine_match_over(&pb->world, &pb->params) ? 5 : 4;
    s->world = pb->world;
    s->map = pb->map;
    s->params = pb->params;
    s->me = pb->focus;
    s->n = pb->nplayers;
    memcpy(s->name, pb->name, sizeof s->name);
    s->waiting_on = -1;
    s->server_alive = true;
    s->replay = true;
    s->no_fog = !pb->fog;
    char speed[24];
    int x4 = speeds_x4[pb->speed];
    if (x4 % 4)
        snprintf(speed, sizeof speed, "%.2gx", x4 / 4.0);
    else
        snprintf(speed, sizeof speed, "%dx", x4 / 4);
    char who[24];
    snprintf(who, sizeof who, pb->fog ? "%c 的視角" : "全知（焦點 %c）", 'A' + pb->focus);
    if (pb->live)
        snprintf(s->replay_status, sizeof s->replay_status, " 觀戰 第 %d/%d 拍 | %s | %s | 指紋 %016" PRIx64 " ",
                 pb->world.tick, pb->ticks, pb->paused ? "暫停（空白繼續）" : "即時", who, world_fingerprint(&pb->world));
    else
        snprintf(s->replay_status, sizeof s->replay_status, " 重播 第 %d/%d 拍 | %s %s | %s | 指紋 %016" PRIx64 " ",
                 pb->world.tick, pb->ticks, pb->paused ? "暫停" : "播放", speed, who, world_fingerprint(&pb->world));
    memcpy(s->log, pb->log, sizeof s->log); /* was pb->hist: the log panel showed garbage */
    memcpy(s->tone, pb->tone, sizeof s->tone);
    s->nlog = pb->nlog;
    memcpy(s->ev, pb->ring, sizeof s->ev);
    s->ev_seq = pb->ev_seq;
    s->ev_epoch = pb->ev_epoch;
    s->stats = pb->stats;
    memset(s->march_dest, -1, sizeof s->march_dest);
    for (int i = 0; i < MAX_MARCH; i++) {
        const March *mv = &pb->world.march[i];
        if (!mv->used)
            continue;
        if (mv->dest >= 0) {
            s->march_dest[i] = mv->dest;
            continue;
        }
        /* a recording has the arrival tick's CMD_REVEAL; under fog, only the focused player's own marches */
        const March *lead = mv->follow >= 0 && mv->follow < MAX_MARCH ? &pb->world.march[mv->follow] : mv;
        if (pb->fog && lead->player != pb->focus)
            continue;
        int dest = cmdlog_reveal_dest(pb->hist, &pb->world, &pb->map, lead);
        if (dest >= 0)
            s->march_dest[i] = (int8_t)dest;
    }
    s->replay_ticks = pb->ticks;
    s->replay_paused = pb->paused;
    s->replay_speed_x4 = x4;
    s->spectator = pb->live;
}

/* ---------- event ring and statistics ---------- */

void ui_ring_push(UiEvent *ring, uint32_t *seq, const Events *ev, int32_t tick)
{
    for (int i = 0; i < ev->n; i++) {
        UiEvent *u = &ring[*seq % UI_EV_RING];
        u->tick = tick;
        u->e = ev->ev[i];
        (*seq)++;
    }
}

void ui_stats_reset(UiStats *st)
{
    memset(st, 0, sizeof *st);
    st->hist_every = TICKS_PER_SEC;
}

void ui_stats_feed(UiStats *st, const World *w, const Events *ev, int nplayers)
{
    for (int i = 0; i < ev->n; i++) {
        const Event *e = &ev->ev[i];
        bool a_ok = e->a >= 0 && e->a < MAX_P, b_ok = e->b >= 0 && e->b < MAX_P;
        switch (e->type) {
        case EV_FIGHT:
            st->fights++;
            if (a_ok) {
                st->won[e->a]++;
                st->merit[e->a] += e->value;
            }
            break;
        case EV_CAPTURE: if (a_ok) st->captures[e->a]++; break;
        case EV_DEPART: if (a_ok) st->departs[e->a]++; break;
        case EV_JOIN: if (a_ok && e->value) st->joins[e->a]++; break;
        case EV_DEFECT: if (a_ok) st->defects[e->a]++; break;
        case EV_CARD_USED: if (a_ok) st->cards[e->a]++; break;
        case EV_LINE_OPEN:
            if (a_ok) st->lines[e->a]++;
            if (b_ok) st->lines[e->b]++;
            break;
        default: break;
        }
    }
    for (int k = 0; k < nplayers; k++) {
        int u = engine_total_units(w, k);
        if (u > st->peak_units[k])
            st->peak_units[k] = u;
    }
    if (st->hist_every <= 0)
        st->hist_every = TICKS_PER_SEC;
    if (w->tick > 0 && w->tick % st->hist_every == 0) {
        if (st->nhist == UI_HIST) { /* full: keep every other sample at twice the spacing */
            for (int i = 0; i < UI_HIST / 2; i++)
                memcpy(st->hist[i], st->hist[2 * i + 1], sizeof st->hist[i]);
            st->nhist = UI_HIST / 2;
            st->hist_every *= 2;
            if (w->tick % st->hist_every != 0)
                return;
        }
        memcpy(st->hist[st->nhist++], w->score, sizeof st->hist[0]);
    }
}
