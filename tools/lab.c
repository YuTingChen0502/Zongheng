/* lab.c - zh-lab: an offline sandbox for tuning the parameters (no server, no network).
 *
 *   build/zh-lab                          # 4 players on maps/short4.txt, short preset
 *   build/zh-lab -n 6 --standard
 *   build/zh-lab --params params/lab.txt  # start from a saved file; 儲存 writes back to it
 *   build/zh-lab -m maps/sanguo7.txt -n 3 # another map; the panel's 地圖 / 人數 row changes both later
 *
 * One process runs the rules engine. Seat A is played through the normal graphical interface
 * (it implements ui.h like the client does), the other seats by bot_decide() as in tools/sim.c.
 * The parameter panel (F1 or `) changes the live Params between ticks: engine_step() reads them
 * every tick, so the change shows from the next tick on. A march keeps the arrival tick it had
 * when it set out (engine.c depart()), so a new 行軍時間 applies to marches sent after the change.
 * Panel values can be saved as a "key = value" file (params.h: params_format / params_parse).
 * The 地圖 row steps through the lobby's maps (map.h room_maps, files picked as the server picks them) and a
 * -m file not on that list; 人數 goes up to the map's capitals. Either starts the match over.
 *
 * Not here: secret-line messages and intel cards need the server.
 */
#include <getopt.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bot_brain.h"
#include "engine.h"
#include "gui.h"
#include "net.h"
#include "params.h"
#include "playback.h"

/* ---------- the sandbox ---------- */

typedef struct {
    bool used;
    uint16_t id;
    uint8_t from, dest;
    uint8_t nonce[NONCE_LEN];
    int32_t at; /* tick the reveal must run on (the arrival); INT32_MAX until the depart goes out */
} Pending;

typedef struct {
    int me;
    int32_t tick;
    uint16_t next_id;
    Pending pend[MAX_MARCH];
} Seat;

static const int speeds_x4[] = {1, 2, 4, 8, 16, 32}; /* 0.25x .. 8x */
#define NSPEED ((int)(sizeof speeds_x4 / sizeof speeds_x4[0]))

static struct {
    int n;
    bool standard;
    uint64_t seed;
    char map_path[256];
    int room_map; /* room_maps[] id (the lobby's list), -1 for a -m file that is not on it */
    int max_n;    /* most players the map takes: one per capital */
    char custom_path[256]; /* the -m file when it is not on the list: the map picker keeps it as a choice */
    char params_path[256];
    Map map;
    Params P;   /* live: the panel edits these */
    Params ref; /* the preset, to mark changed values */
    World w;
    TickInput in;
    Seat seat[MAX_P];
    Rng rng[MAX_P];
    Cmd queue[MAX_CMDS]; /* seat A's commands for the next tick */
    int nqueue;
    bool auto_a, paused, no_fog, quit;
    int speed;
    int64_t last_ms, carry_ms;
    char log[UI_LOG_LINES][UI_LOG_LEN];
    int tone[UI_LOG_LINES];
    int nlog;
    UiEvent ring[UI_EV_RING];
    uint32_t ev_seq, ev_epoch;
    UiStats stats;
} L;

static void say(int tone, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(int tone, const char *fmt, ...)
{
    if (L.nlog == UI_LOG_LINES) {
        memmove(L.log[0], L.log[1], sizeof L.log[0] * (UI_LOG_LINES - 1));
        memmove(L.tone, L.tone + 1, sizeof L.tone[0] * (UI_LOG_LINES - 1));
        L.nlog--;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(L.log[L.nlog], UI_LOG_LEN, fmt, ap);
    va_end(ap);
    L.tone[L.nlog++] = tone;
}

static void restart(void)
{
    engine_init(&L.w, &L.map, &L.P, L.seed);
    memset(L.seat, 0, sizeof L.seat);
    for (int k = 0; k < L.n; k++) {
        L.seat[k].me = k;
        rng_seed(&L.rng[k], L.seed ^ (0xA5A5A5A5ULL * (uint64_t)(k + 1)));
    }
    L.nqueue = 0;
    L.carry_ms = 0;
    L.nlog = 0;
    L.ev_epoch++;
    ui_stats_reset(&L.stats);
    say(TONE_NET, "沙盒開局：%d 位玩家，種子 %" PRIu64 "。F1 或 ` 開參數面板", L.n, L.seed);
}

/* A depart with a secret destination; the reveal goes out on the arrival tick (R3.5). */
static Pending *new_move(Seat *s, int from, int count, int dest, Cmd *c)
{
    Pending *pd = NULL;
    for (int i = 0; i < MAX_MARCH && !pd; i++)
        if (!s->pend[i].used)
            pd = &s->pend[i];
    if (!pd)
        return NULL;
    pd->used = true;
    pd->id = s->next_id++;
    pd->from = (uint8_t)from;
    pd->dest = (uint8_t)dest;
    pd->at = INT32_MAX;
    for (int i = 0; i < NONCE_LEN; i++)
        pd->nonce[i] = (uint8_t)rng_next(&L.rng[s->me]);
    memset(c, 0, sizeof *c);
    c->op = CMD_DEPART;
    c->u.depart.from = (uint8_t)from;
    c->u.depart.count = (uint16_t)count;
    c->u.depart.depart_id = pd->id;
    engine_commit((uint8_t)dest, pd->nonce, pd->id, c->u.depart.commit);
    return pd;
}

static void put(int k, const Cmd *c)
{
    if (L.in.ncmd[k] >= MAX_CMDS)
        return;
    L.in.cmd[k][L.in.ncmd[k]++] = *c;
    if (c->op != CMD_DEPART)
        return;
    for (int i = 0; i < MAX_MARCH; i++) { /* the march arrives march_ticks from this tick */
        Pending *pd = &L.seat[k].pend[i];
        if (pd->used && pd->id == c->u.depart.depart_id && pd->at == INT32_MAX)
            pd->at = L.w.tick + L.P.march_ticks;
    }
}

static void io_cmd(void *ctx, const Cmd *c) { put(((Seat *)ctx)->me, c); }

static bool io_move(void *ctx, int from, int count, int dest)
{
    Seat *s = ctx;
    Cmd c;
    if (L.in.ncmd[s->me] >= MAX_CMDS || !new_move(s, from, count, dest, &c))
        return false;
    put(s->me, &c);
    return true;
}

static void rname(int r, char out[REGION_NAME_LEN]) { bot_region_name(&L.map, r, out); }

static void log_events(const Events *ev, int32_t t)
{
    char rn[REGION_NAME_LEN];
    for (int i = 0; i < ev->n; i++) {
        const Event *e = &ev->ev[i];
        char a = e->a >= 0 ? (char)('A' + e->a) : '?', b = e->b >= 0 ? (char)('A' + e->b) : '?';
        rname(e->region, rn);
        switch (e->type) {
        case EV_FIGHT:
            if (e->a >= 0)
                say(TONE_BAD, "[%d] 交火 %s：%c 勝，戰功 +%d.%02d", t, rn, a, e->value / CENTI, e->value % CENTI);
            else
                say(TONE_BAD, "[%d] 交火 %s：同歸於盡", t, rn);
            break;
        case EV_CAPTURE: say(TONE_GOOD, "[%d] %c 佔領 %s", t, a, rn); break;
        case EV_ELIMINATED: say(TONE_BAD, "[%d] %c 全軍覆沒淘汰", t, a); break;
        case EV_ENDGAME: say(TONE_BAD, "[%d] 收網開始，得分加倍", t); break;
        case EV_HQ_BLOCKED: say(TONE_ALERT, "[%d] %c 被 %c 主城的開局保護擋回", t, a, b); break;
        case EV_REVEAL_FAIL: say(TONE_ALERT, "[%d] %c 揭曉失敗，退回 %s", t, a, rn); break;
        case EV_JOIN: say(TONE_PLAIN, "[%d] %c %s %c 的聯手（%s）", t, a, e->value ? "加入" : "被拒於", b, rn); break;
        case EV_DEFECT: say(TONE_BAD, "[%d] %c 倒戈（%s）", t, a, rn); break;
        case EV_LINE_OPEN: say(TONE_LINE, "[%d] %c 和 %c 開密線", t, a, b); break;
        case EV_LINE_CLOSE: say(TONE_LINE, "[%d] %c 掛斷 %c 的密線", t, a, b); break;
        default: break;
        }
    }
}

static void step(void)
{
    int32_t t = L.w.tick;
    Events ev;
    memset(&L.in, 0, sizeof L.in);
    for (int k = 0; k < L.n; k++) {
        Seat *s = &L.seat[k];
        s->tick = t;
        for (int i = 0; i < MAX_MARCH; i++) { /* reveals due now */
            Pending *pd = &s->pend[i];
            if (!pd->used || pd->at > t)
                continue;
            if (pd->at == t) {
                Cmd c;
                memset(&c, 0, sizeof c);
                c.op = CMD_REVEAL;
                c.u.reveal.depart_id = pd->id;
                c.u.reveal.dest = pd->dest;
                memcpy(c.u.reveal.nonce, pd->nonce, NONCE_LEN);
                put(k, &c);
            }
            pd->used = false;
        }
        if (k == 0 && !L.auto_a) {
            for (int i = 0; i < L.nqueue; i++)
                put(0, &L.queue[i]);
            L.nqueue = 0;
            continue;
        }
        BotView v = {&L.w, &L.map, &L.P, L.n, k, NULL, 0, &L.rng[k]};
        BotIO io = {s, io_cmd, io_move, NULL, NULL};
        bot_decide(&v, &io);
    }
    for (int k = 0; k < L.n; k++) /* a depart that never went out (full input, queue dropped): forget it */
        for (int i = 0; i < MAX_MARCH; i++)
            if (L.seat[k].pend[i].used && L.seat[k].pend[i].at == INT32_MAX)
                L.seat[k].pend[i].used = false;
    engine_step(&L.w, &L.map, &L.P, &L.in, &ev);
    ui_ring_push(L.ring, &L.ev_seq, &ev, t);
    ui_stats_feed(&L.stats, &L.w, &ev, L.n);
    log_events(&ev, t);
}

/* ---------- ui.h ---------- */

void ui_snapshot(UiSnapshot *s)
{
    int64_t now = now_ms();
    int64_t dt = L.last_ms ? now - L.last_ms : 0;
    L.last_ms = now;
    if (!L.paused && !engine_match_over(&L.w, &L.P)) {
        L.carry_ms += dt * speeds_x4[L.speed] / 4;
        int n = (int)(L.carry_ms / TICK_MS);
        L.carry_ms -= (int64_t)n * TICK_MS;
        if (n > 64) /* a stalled frame: do not try to catch up all at once */
            n = 64;
        for (int i = 0; i < n && !engine_match_over(&L.w, &L.P); i++)
            step();
    }

    memset(s, 0, sizeof *s);
    s->phase = engine_match_over(&L.w, &L.P) ? 5 : 4;
    s->world = L.w;
    s->map = L.map;
    s->params = L.P;
    s->me = 0;
    s->n = L.n;
    for (int k = 0; k < L.n; k++)
        snprintf(s->name[k], sizeof s->name[k], k == 0 ? (L.auto_a ? "你(自動)" : "你") : "電腦%d", k);
    s->waiting_on = -1;
    s->server_alive = true;
    for (int k = 0; k < MAX_P; k++)
        s->rtt[k] = -1;
    s->server_rtt = -1;
    s->no_fog = L.no_fog;
    char speed[16];
    int x4 = speeds_x4[L.speed];
    if (x4 % 4)
        snprintf(speed, sizeof speed, "%.2gx", x4 / 4.0);
    else
        snprintf(speed, sizeof speed, "%dx", x4 / 4);
    snprintf(s->replay_status, sizeof s->replay_status,
             " 沙盒 第 %d/%d 拍 | %s %s | A %s | %s | F1 參數面板  P 暫停  +/- 速度  R 重開  B 自動  V 視野 ", L.w.tick,
             L.P.match_ticks, L.paused ? "暫停" : "進行", speed, L.auto_a ? "自動" : "手動", L.no_fog ? "全知" : "迷霧");
    memcpy(s->log, L.log, sizeof s->log);
    memcpy(s->tone, L.tone, sizeof s->tone);
    s->nlog = L.nlog;
    memcpy(s->ev, L.ring, sizeof s->ev);
    s->ev_seq = L.ev_seq;
    s->ev_epoch = L.ev_epoch;
    s->stats = L.stats;
    memset(s->march_dest, -1, sizeof s->march_dest);
    for (int i = 0; i < MAX_MARCH; i++) { /* our marches (and those following ours): we know where */
        const March *mv = &L.w.march[i];
        if (!mv->used)
            continue;
        if (mv->dest >= 0) {
            s->march_dest[i] = mv->dest;
            continue;
        }
        const March *lead = mv->follow >= 0 && mv->follow < MAX_MARCH ? &L.w.march[mv->follow] : mv;
        if (lead->player != 0)
            continue;
        for (int j = 0; j < MAX_MARCH; j++) {
            const Pending *pd = &L.seat[0].pend[j];
            if (pd->used && pd->id == lead->depart_id && pd->from == lead->from) {
                s->march_dest[i] = (int8_t)pd->dest;
                break;
            }
        }
    }
    s->replay_ticks = L.P.match_ticks;
}

static bool can_queue(void) { return !L.auto_a && !engine_match_over(&L.w, &L.P) && L.nqueue < MAX_CMDS - 4; }

static void queue(const Cmd *c)
{
    if (can_queue())
        L.queue[L.nqueue++] = *c;
}

bool ui_queue_move(int from, int count, int dest)
{
    Cmd c;
    if (!can_queue() || !new_move(&L.seat[0], from, count, dest, &c))
        return false;
    L.queue[L.nqueue++] = c;
    return true;
}

bool ui_queue_join(int region, int leader)
{
    int size;
    if (leader < 0)
        leader = bot_strongest_other(&L.w, L.n, region, 0, &size);
    if (leader < 0 || !can_queue())
        return false;
    Cmd c;
    memset(&c, 0, sizeof c);
    c.op = CMD_JOIN;
    c.u.join.leader = (uint8_t)leader;
    c.u.join.region = (uint8_t)region;
    queue(&c);
    return true;
}

void ui_queue_defect(void)
{
    Cmd c;
    memset(&c, 0, sizeof c);
    c.op = CMD_DEFECT;
    queue(&c);
}

void ui_toggle_allow(int player)
{
    if (player <= 0 || player >= L.n)
        return;
    Cmd c;
    memset(&c, 0, sizeof c);
    c.op = CMD_ALLOW;
    c.u.allow.add = (L.w.allow[0] >> player) & 1 ? 0 : 1;
    c.u.allow.player = (uint8_t)player;
    queue(&c);
}

void ui_call(int player)
{
    if (player <= 0 || player >= L.n)
        return;
    Cmd c;
    memset(&c, 0, sizeof c);
    c.op = CMD_LINE;
    c.u.line.open = L.w.line[0] == player ? 0 : 1;
    c.u.line.peer = (uint8_t)player;
    queue(&c);
}

bool ui_send_line(const char *text)
{
    say(TONE_LINE, "[密線] 你：%s（沙盒裡電腦玩家不會回話）", text);
    return true;
}

/* intel cards are dealt by the server */
bool ui_use_watch(int region) { (void)region; return false; }
bool ui_use_tap(int a, int b) { (void)a; (void)b; return false; }
bool ui_voice(void) { return false; }
void ui_pick_nation(int digit) { (void)digit; }
bool ui_connect(const char *name, const char *server) { (void)name; (void)server; return false; }
void ui_reset(void) {}
bool ui_replay_start(void) { return false; }
void ui_replay_stop(void) {}
void ui_quit(void) { L.quit = true; }
bool ui_should_exit(void) { return L.quit; }

/* ---------- parameter file ---------- */

static int load_params(const char *path, Params *p, char *err, size_t errlen)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        snprintf(err, errlen, "打不開 %s", path);
        return -1;
    }
    static char buf[16384];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return params_parse(p, buf, err, errlen);
}

static int save_params(const char *path, const Params *p)
{
    char dir[256];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        mkdir(dir, 0755); /* params/ on the first save; an existing one is fine */
    }
    static char buf[16384];
    int n = params_format(p, buf, sizeof buf);
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    bool ok = fwrite(buf, 1, (size_t)n, f) == (size_t)n;
    return fclose(f) == 0 && ok ? 0 : -1;
}

static void preset(Params *p)
{
    if (L.standard)
        params_standard(p, L.n);
    else
        params_short(p, L.n);
}

/* ---------- keys and the panel ---------- */

static bool panel_open = true;
static float panel_scroll;
static char panel_msg[160];
static Color panel_msg_color;

static void note(Color c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void note(Color c, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(panel_msg, sizeof panel_msg, fmt, ap);
    va_end(ap);
    panel_msg_color = c;
}

static void do_restart(bool new_seed)
{
    if (new_seed)
        L.seed++;
    restart();
    g.cur = L.map.hq[0];
    g.src = -1;
}

/* ---------- the map: the lobby's list (map.h room_maps), picked in the panel ---------- */

/* The file for room map id with n players, as the server's room_resolve_map / pick_map choose it. */
static void map_file(int id, int n, char *out, size_t len)
{
    const char *pre[2] = {L.standard ? "std" : "short", L.standard ? "short" : "std"};
    if (room_maps[id].file) {
        snprintf(out, len, "%s", room_maps[id].file);
        return;
    }
    for (int i = 0; id == ROOM_MAP_CLASSIC && i < 2; i++) {
        snprintf(out, len, "maps/classic/%s%d.txt", pre[i], n);
        if (access(out, R_OK) == 0)
            return;
    }
    for (int i = 0; i < 2; i++) { /* 問鼎, or 棋枰 without this size */
        snprintf(out, len, "maps/%s%d.txt", pre[i], n);
        if (access(out, R_OK) == 0)
            return;
    }
    snprintf(out, len, "maps/grid7.txt");
}

/* Most players a -m file takes: the most it loads with (one per capital). */
static int file_max(const char *path)
{
    static Map m;
    char err[160];
    for (int n = MAX_P; n > 2; n--)
        if (map_load_grid(&m, path, n, err, sizeof err) == 0)
            return n;
    return 2;
}

static int map_max(int id) { return id >= 0 ? room_maps[id].max : file_max(L.custom_path); }

static const char *map_name(int id)
{
    if (id >= 0)
        return room_maps[id].name;
    const char *slash = strrchr(L.custom_path, '/');
    return slash ? slash + 1 : L.custom_path;
}

/* Room map id (-1: the -m file) with n players: load it and start over on it. If it does not load, says why
 * in the panel and the match on screen goes on. */
static void set_map(int id, int n)
{
    static Map m;
    char path[256], err[160];
    int max = map_max(id);
    if (n > max)
        n = max;
    if (n < 2)
        n = 2;
    if (id >= 0)
        map_file(id, n, path, sizeof path);
    else
        snprintf(path, sizeof path, "%s", L.custom_path);
    if (map_load_grid(&m, path, n, err, sizeof err) < 0) {
        note(C_RED, "%s：%s", path, err);
        return;
    }
    L.map = m;
    L.n = n;
    L.room_map = id;
    L.max_n = max;
    snprintf(L.map_path, sizeof L.map_path, "%s", path);
    L.P.players = L.ref.players = n; /* the presets differ by nothing else (params.c) */
    input_reset();                   /* a selection or open menu may name a castle the new map lacks */
    g.hover = -1;
    do_restart(false);
    note(C_GREEN, "%s %d 人：%s", map_name(id), n, path);
}

/* The next map on the list (dir +1 / -1), the -m file included when it is not one of them. */
static int next_map(int dir)
{
    int lo = L.custom_path[0] ? -1 : 0, span = ROOM_MAPS - lo;
    return ((L.room_map - lo + dir) % span + span) % span + lo;
}

static bool lab_key(int ch)
{
    switch (ch) {
    case '`': panel_open = !panel_open; return true;
    case 'P': L.paused = !L.paused; return true;
    case '+': case '=': if (L.speed < NSPEED - 1) L.speed++; return true;
    case '-': case '_': if (L.speed > 0) L.speed--; return true;
    case 'R': do_restart(true); return true;
    case 'B': L.auto_a = !L.auto_a; L.nqueue = 0; return true;
    case 'V': L.no_fog = !L.no_fog; return true;
    default: return false;
    }
}

static void lab_draw(void)
{
    float W = (float)GetScreenWidth();
    if (IsKeyPressed(KEY_F1))
        panel_open = !panel_open;
    if (!panel_open) {
        /* left of the header's 選單 / 音效 / 風格 buttons (gui_panel.c: each 96 wide, 8 apart, from W - 98) */
        Rectangle tab = {W - FS(410), FS(8), FS(96), FS(40)};
        g.extra = tab;
        if (button(tab, "參數 F1", true, false))
            panel_open = true;
        return;
    }

    Rectangle r = {g.side.x, g.side.y, g.side.width, g.log.y + g.log.height - g.side.y};
    g.extra = r;
    DrawRectangleRounded(rect_inset(r, -FS(4)), 0.03f, 8, C_BG); /* hide the side panel underneath */
    panel(r, theme_is_gufeng() ? C_PANEL : (Color){18, 22, 32, 255});
    float pad = FS(12), x = r.x + pad, w = r.width - 2 * pad, y = r.y + pad;
    float bh = FS(28), gap = FS(6), sbw = FS(30);

    text("參數面板", x, y, FS(18), C_GOLD);
    text("改動下一拍就生效", x + FS(84), y + FS(4), FS(13), C_DIM);
    Rectangle close = {x + w - FS(28), y - FS(2), FS(28), FS(26)};
    if (button(close, "×", true, false))
        panel_open = false;
    y += FS(30);

    /* run controls */
    float bw = (w - 4 * gap) / 5;
    Rectangle b = {x, y, bw, bh};
    if (button(b, L.paused ? "繼續" : "暫停", true, L.paused))
        L.paused = !L.paused;
    b.x += bw + gap;
    if (button(b, "慢 −", L.speed > 0, false))
        L.speed--;
    b.x += bw + gap;
    if (button(b, "快 +", L.speed < NSPEED - 1, false))
        L.speed++;
    b.x += bw + gap;
    if (button(b, "A 自動", true, L.auto_a)) {
        L.auto_a = !L.auto_a;
        L.nqueue = 0;
    }
    b.x += bw + gap;
    if (button(b, "全知", true, L.no_fog))
        L.no_fog = !L.no_fog;
    y += bh + gap;

    /* file and match controls */
    b = (Rectangle){x, y, bw, bh};
    if (button_colored(b, "重開本局", C_GOLD, true)) {
        do_restart(false);
        note(C_GREEN, "已用目前參數重開（同一個種子）");
    }
    b.x += bw + gap;
    if (button_colored(b, "換種子", C_GOLD, true)) {
        do_restart(true);
        note(C_GREEN, "換種子重開：%" PRIu64, L.seed);
    }
    b.x += bw + gap;
    if (button_colored(b, "儲存", C_GREEN, true)) {
        if (save_params(L.params_path, &L.P) == 0)
            note(C_GREEN, "已儲存到 %s", L.params_path);
        else
            note(C_RED, "無法寫入 %s", L.params_path);
    }
    b.x += bw + gap;
    if (button_colored(b, "載入", C_GREEN, true)) {
        char err[160];
        if (load_params(L.params_path, &L.P, err, sizeof err) == 0)
            note(C_GREEN, "已載入 %s", L.params_path);
        else
            note(C_RED, "%s", err);
    }
    b.x += bw + gap;
    if (button_colored(b, "還原預設", C_RED, true)) {
        preset(&L.P);
        note(C_DIM, "已還原為 %s 預設值", L.standard ? "standard" : "short");
    }
    y += bh + gap;

    /* map and players: either starts the match over */
    float lw = FS(40), half = w * 0.6f;
    text("地圖", x, y + (bh - FS(15)) / 2, FS(15), C_TEXT);
    Rectangle prev = {x + lw, y, sbw, bh}, next = {x + half - gap - sbw, y, sbw, bh};
    if (button(prev, "<", true, false))
        set_map(next_map(-1), L.n);
    if (button(next, ">", true, false))
        set_map(next_map(+1), L.n);
    Rectangle name = {prev.x + sbw, y, next.x - prev.x - sbw, bh};
    text_center(map_name(L.room_map), name, FS(16), C_GOLD);
    if (mouse_in(name)) {
        char tip[320];
        snprintf(tip, sizeof tip, "%s%s%s，最多 %d 人。換地圖或人數會重開本局", L.map.title[0] ? L.map.title : "",
                 L.map.title[0] ? "，" : "", L.map_path, L.max_n);
        tooltip(tip);
    }
    float px = x + half + gap;
    text("人數", px, y + (bh - FS(15)) / 2, FS(15), C_TEXT);
    Rectangle less = {px + lw, y, sbw, bh}, more = {x + w - sbw, y, sbw, bh};
    if (button(less, "−", L.n > 2, false))
        set_map(L.room_map, L.n - 1);
    if (button(more, "+", L.n < L.max_n, false))
        set_map(L.room_map, L.n + 1);
    char nb[8];
    snprintf(nb, sizeof nb, "%d", L.n);
    text_center(nb, (Rectangle){less.x + sbw, y, more.x - less.x - sbw, bh}, FS(16), C_TEXT);
    y += bh + gap;
    if (panel_msg[0])
        text_fit(panel_msg, x, y, FS(13), w, panel_msg_color);
    else
        text_fit(L.params_path, x, y, FS(13), w, C_FAINT);
    y += FS(20);
    DrawLineEx((Vector2){x, y}, (Vector2){x + w, y}, 1, Fade(C_EDGE, 0.8f));
    y += FS(6);

    /* the fields, scrolled with the wheel */
    Rectangle list = {r.x, y, r.width, r.y + r.height - pad - y};
    float rh = FS(30);
    float content = (float)params_nfields * rh;
    if (mouse_in(list))
        panel_scroll -= GetMouseWheelMove() * rh * 2;
    float max_scroll = content > list.height ? content - list.height : 0;
    if (panel_scroll > max_scroll)
        panel_scroll = max_scroll;
    if (panel_scroll < 0)
        panel_scroll = 0;
    BeginScissorMode((int)list.x, (int)list.y, (int)list.width, (int)list.height);
    for (int i = 0; i < params_nfields; i++) {
        const ParamField *f = &params_fields[i];
        float ry = list.y + (float)i * rh - panel_scroll;
        if (ry + rh < list.y || ry > list.y + list.height)
            continue;
        bool inside = ry >= list.y - 1 && ry + rh <= list.y + list.height + 1; /* only whole rows take clicks */
        int v = params_get(&L.P, f), ref = params_get(&L.ref, f);
        if (i % 2)
            DrawRectangleRec((Rectangle){r.x + FS(4), ry, r.width - FS(8), rh},
                             Fade(theme_is_gufeng() ? C_TEXT : WHITE, theme_is_gufeng() ? 0.04f : 0.03f));
        float ty = ry + (rh - FS(15)) / 2;
        char lab[96];
        const char *unit = f->kind == PF_TICKS ? "（秒）" : f->kind == PF_CENTI ? "（分）" : f->kind == PF_PCT ? "（%）" : "";
        snprintf(lab, sizeof lab, "%s%s", f->label, unit);
        text_fit(lab, x, ty, FS(15), w * 0.5f, C_TEXT);
        if (f->restart)
            text("重開生效", x + w * 0.5f - FS(4) - text_size("重開生效", FS(11)).x, ty + FS(3), FS(11), C_FAINT);
        Rectangle minus = {x + w - 2 * sbw - FS(92), ry + FS(3), sbw, rh - FS(6)};
        Rectangle plus = {x + w - sbw, ry + FS(3), sbw, rh - FS(6)};
        char val[32];
        params_value_text(&L.P, f, val, sizeof val);
        Rectangle vr = {minus.x + sbw, ry, plus.x - minus.x - sbw, rh};
        text_center(val, vr, FS(16), v != ref ? C_GOLD : C_TEXT);
        int stepv = f->step * (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT) ? 10 : 1);
        if (button(minus, "−", inside && v > f->min, false))
            params_set(&L.P, f, v - stepv);
        if (button(plus, "+", inside && v < f->max, false))
            params_set(&L.P, f, v + stepv);
        if (inside && mouse_in((Rectangle){x, ry, w * 0.5f, rh})) {
            char tip[160], rv[32];
            params_value_text(&L.ref, f, rv, sizeof rv);
            snprintf(tip, sizeof tip, "%s（%s）預設 %s。按住 Shift 一次調 10 格%s", f->label, f->key, rv,
                     f->restart ? "；按「重開本局」才生效" : "");
            tooltip(tip);
        }
    }
    EndScissorMode();
    if (max_scroll > 0) { /* scroll bar */
        float th = list.height * list.height / content;
        float ty = list.y + (list.height - th) * panel_scroll / max_scroll;
        DrawRectangleRounded((Rectangle){r.x + r.width - FS(6), ty, FS(3), th}, 1, 4, Fade(C_EDGE, 0.9f));
    }
}

/* ---------- main ---------- */

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [-n players] [-m map] [--standard] [--params FILE] [-s seed] [--font FILE]\n"
            "  an offline sandbox: you play A against bots and tune the parameters live (F1)\n"
            "  -m FILE        start on this map (default: maps/short<n>.txt); the panel's 地圖/人數 change it later\n"
            "  --params FILE  load these values at start; 儲存/載入 in the panel use this file (default params/lab.txt)\n",
            argv0);
}

int main(int argc, char **argv)
{
    static struct option opts[] = {{"standard", no_argument, NULL, 'S'}, {"params", required_argument, NULL, 'p'},
                                   {"font", required_argument, NULL, 'F'}, {"help", no_argument, NULL, 'h'},
                                   {0, 0, 0, 0}};
    L.n = 4;
    L.seed = 1;
    const char *map_path = NULL, *params_path = NULL;
    int ch;
    while ((ch = getopt_long(argc, argv, "n:m:s:h", opts, NULL)) != -1) {
        switch (ch) {
        case 'n': L.n = atoi(optarg); break;
        case 'm': map_path = optarg; break;
        case 's': L.seed = strtoull(optarg, NULL, 10); break;
        case 'S': L.standard = true; break;
        case 'p': params_path = optarg; break;
        case 'F': ui_font = optarg; break;
        default: usage(argv[0]); return ch == 'h' ? 0 : 1;
        }
    }
    if (L.n < 2 || L.n > MAX_P || optind != argc) {
        usage(argv[0]);
        return 1;
    }
    char err[256];
    L.room_map = 0; /* 問鼎: maps/short<n> (std<n> with --standard), as zh-sim and the server pick it */
    for (int id = 0; map_path && id < ROOM_MAPS; id++)
        if (room_maps[id].file && strcmp(room_maps[id].file, map_path) == 0)
            L.room_map = id;
    if (map_path && L.room_map == 0) { /* a file not on the list */
        L.room_map = -1;
        snprintf(L.custom_path, sizeof L.custom_path, "%s", map_path);
        snprintf(L.map_path, sizeof L.map_path, "%s", map_path);
    } else {
        map_file(L.room_map, L.n, L.map_path, sizeof L.map_path);
    }
    if (map_load_grid(&L.map, L.map_path, L.n, err, sizeof err) < 0) {
        fprintf(stderr, "zh-lab: %s: %s\n", L.map_path, err);
        return 1;
    }
    L.max_n = map_max(L.room_map);
    preset(&L.ref);
    L.P = L.ref;
    snprintf(L.params_path, sizeof L.params_path, "%s", params_path ? params_path : "params/lab.txt");
    if (params_path && load_params(params_path, &L.P, err, sizeof err) < 0) {
        fprintf(stderr, "zh-lab: %s\n", err);
        return 1;
    }
    L.speed = 2; /* 1x */
    restart();
    ui_extra_key = lab_key;
    gui_extra_draw = lab_draw;
    ui_run();
    return 0;
}
