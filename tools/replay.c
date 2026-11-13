/* replay.c - play a recorded match back from the server's command log (design doc 5.12)
 *
 * The server stores the seed, the parameters, the map and every player's commands for
 * every tick (plus "offline from tick t" markers, 5.7). Feeding exactly those inputs to
 * the same engine_step() the players ran reproduces the match tick for tick, so the
 * final fingerprint must equal the one the players reported. That makes the log useful
 * for chasing desyncs (5.8) and for showing a recorded conflict at the demo.
 *
 *   zh-replay game.zhlog                    watch it in the ncurses interface
 *   zh-replay --check game.zhlog            run it headless, print fingerprint and scores
 *   zh-replay --check --expect HEX file     ... and exit 2 unless the fingerprint is HEX
 *   zh-replay --check --until T file        stop after tick T (bisecting a desync)
 *
 * Single-threaded: the interface calls ui_snapshot() about 20 times a second and the
 * replay advances inside it, so there is nothing to lock.
 */
#include <errno.h>
#include <getopt.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "engine.h"
#include "frame.h"
#include "map.h"
#include "net.h"
#include "params.h"
#include "proto.h"
#include "ui.h"

/* ---------- the log ---------- */

typedef struct {
    uint8_t n;
    Cmd *cmd;          /* NULL when n == 0 */
} TickCmds;

static struct {
    uint8_t version, nplayers, preset;
    uint32_t match_ticks_hdr;
    uint64_t seed;
    char map_text[MAP_TEXT_MAX + 1];
    Map map;
    Params params;
    int32_t ticks;                   /* match length in ticks */
    TickCmds *cmds;                  /* [tick * MAX_P + player] */
    bool *have;                      /* same index: a record exists */
    int32_t offline_from[MAX_P];     /* INT32_MAX while online */
    long records, dropped;
} L;

static int get(FILE *f, void *p, size_t n) { return fread(p, 1, n, f) == n ? 0 : -1; }

static int get_u(FILE *f, int bytes, uint64_t *v)
{
    uint8_t b[8];
    if (get(f, b, (size_t)bytes) < 0)
        return -1;
    *v = 0;
    for (int i = 0; i < bytes; i++)
        *v = *v << 8 | b[i];
    return 0;
}

/* Read a .zhlog written by server.c (format in log_open there). Returns 0 or -1 with a message in err. */
static int load_log(const char *path, char *err, size_t errlen)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err, errlen, "%s: %s", path, strerror(errno));
        return -1;
    }
    char magic[6];
    uint64_t v;
    int rc = -1;
    if (get(f, magic, 6) < 0 || memcmp(magic, "ZHLOG1", 6) != 0) {
        snprintf(err, errlen, "%s: not a 縱橫 command log", path);
        goto out;
    }
    if (get_u(f, 1, &v) < 0 || (L.version = (uint8_t)v) < 1 || L.version > 2) {
        snprintf(err, errlen, "log version %u not supported", (unsigned)L.version);
        goto out;
    }
    if (get_u(f, 1, &v) < 0 || (L.nplayers = (uint8_t)v) < 1 || L.nplayers > MAX_P) {
        snprintf(err, errlen, "bad player count");
        goto out;
    }
    if (get_u(f, 1, &v) < 0 || (L.preset = (uint8_t)v) > PRESET_STANDARD) {
        snprintf(err, errlen, "bad preset");
        goto out;
    }
    if (get_u(f, 4, &v) < 0)
        goto trunc;
    L.match_ticks_hdr = (uint32_t)v;
    if (get_u(f, 8, &L.seed) < 0 || get_u(f, 2, &v) < 0 || v > MAP_TEXT_MAX || get(f, L.map_text, (size_t)v) < 0)
        goto trunc;
    L.map_text[v] = '\0';
    char merr[128];
    if (map_parse_grid(&L.map, L.map_text, L.nplayers, merr, sizeof merr) < 0) {
        snprintf(err, errlen, "bad map in log: %s", merr);
        goto out;
    }
    /* the same parameters every client derived from the game setup */
    if (L.preset == PRESET_STANDARD)
        params_standard(&L.params, L.nplayers);
    else
        params_short(&L.params, L.nplayers);
    if (L.match_ticks_hdr)
        L.params.match_ticks = (int)L.match_ticks_hdr;
    L.ticks = L.params.match_ticks;
    L.cmds = calloc((size_t)L.ticks * MAX_P, sizeof *L.cmds);
    L.have = calloc((size_t)L.ticks * MAX_P, sizeof *L.have);
    if (!L.cmds || !L.have) {
        snprintf(err, errlen, "out of memory");
        goto out;
    }
    for (int p = 0; p < MAX_P; p++)
        L.offline_from[p] = INT32_MAX;

    /* records: tick u32 | player u8 | len u16 | tick-command payload */
    for (;;) {
        uint64_t tick, player, len;
        if (get_u(f, 4, &tick) < 0)
            break; /* clean end of file */
        static uint8_t buf[FRAME_MAX_PAYLOAD];
        if (get_u(f, 1, &player) < 0 || get_u(f, 2, &len) < 0 || len > sizeof buf || get(f, buf, (size_t)len) < 0) {
            /* the server died mid-write: keep what we have; the gap check will say where it stops */
            fprintf(stderr, "zh-replay: warning: log cut off after %ld records\n", L.records);
            break;
        }
        L.records++;
        if (player & 0x80) { /* offline marker (5.7) */
            int p = (int)(player & 0x7f);
            if (p < L.nplayers && len == 0 && tick < (uint64_t)L.offline_from[p])
                L.offline_from[p] = (int32_t)tick;
            continue;
        }
        uint32_t t;
        Cmd cmds[MAX_CMDS];
        uint8_t n;
        if (player >= L.nplayers || proto_decode_tick(buf, (size_t)len, &t, cmds, &n, MAX_CMDS) < 0 ||
            t != tick || t >= (uint32_t)L.ticks) {
            L.dropped++; /* commands for after the end, or garbage: no client ever ran them */
            continue;
        }
        size_t i = (size_t)t * MAX_P + player;
        if (L.have[i])
            continue; /* duplicate; X sent it, so the content is the same */
        L.have[i] = true;
        L.cmds[i].n = n;
        if (n) {
            L.cmds[i].cmd = malloc(n * sizeof(Cmd));
            if (!L.cmds[i].cmd) {
                snprintf(err, errlen, "out of memory");
                goto out;
            }
            memcpy(L.cmds[i].cmd, cmds, n * sizeof(Cmd));
        }
    }
    rc = 0;
    goto out;
trunc:
    snprintf(err, errlen, "%s: truncated after %ld records", path, L.records);
out:
    fclose(f);
    return rc;
}

/* ---------- running it ---------- */

static World world;
static int32_t first_gap_tick = -1, first_gap_player = -1;

/* The input of tick t, built exactly the way client.c builds it in tick_main. */
static void tick_input(int32_t t, TickInput *in)
{
    memset(in, 0, sizeof *in);
    for (int p = 0; p < L.nplayers; p++) {
        in->went_offline[p] = t == L.offline_from[p];
        if (t < L.params.cmd_delay || t >= L.offline_from[p] || world.offline[p])
            continue; /* nobody sends for the first ticks (5.6); offline is empty (R7.4) */
        size_t i = (size_t)t * MAX_P + (size_t)p;
        if (!L.have[i]) {
            if (first_gap_tick < 0) { /* a live client would have waited here forever */
                first_gap_tick = t;
                first_gap_player = p;
            }
            continue;
        }
        in->ncmd[p] = L.cmds[i].n;
        if (L.cmds[i].n)
            memcpy(in->cmd[p], L.cmds[i].cmd, L.cmds[i].n * sizeof(Cmd));
    }
}

static void step(Events *ev)
{
    static TickInput in;
    tick_input(world.tick, &in);
    engine_step(&world, &L.map, &L.params, &in, ev);
}

static void restart(void)
{
    engine_init(&world, &L.map, &L.params, L.seed);
}

static void print_scores(void)
{
    for (int k = 0; k < L.nplayers; k++)
        printf("  %c score %" PRId64 ".%02" PRId64 " units %d%s\n", 'A' + k, world.score[k] / CENTI,
               world.score[k] % CENTI, engine_total_units(&world, k),
               L.offline_from[k] != INT32_MAX ? " (offline)" : "");
}

static int run_check(int32_t until, const char *expect)
{
    Events ev;
    restart();
    while (world.tick < L.ticks && world.tick < until)
        step(&ev);
    uint64_t fp = world_fingerprint(&world);
    printf("replay: %d players, seed %016" PRIx64 ", %ld records, tick %d/%d, fingerprint %016" PRIx64 "\n",
           L.nplayers, L.seed, L.records, world.tick, L.ticks, fp);
    for (int k = 0; k < L.nplayers; k++)
        if (L.offline_from[k] != INT32_MAX)
            printf("  %c offline from tick %d\n", 'A' + k, L.offline_from[k]);
    print_scores();
    if (first_gap_tick >= 0) {
        printf("replay: INCOMPLETE log: no commands from player %d for tick %d\n", first_gap_player, first_gap_tick);
        return 1;
    }
    if (expect) {
        uint64_t want = strtoull(expect, NULL, 16);
        printf("replay: fingerprint %s\n", fp == want ? "MATCHES" : "DIFFERS");
        return fp == want ? 0 : 2;
    }
    return 0;
}

/* ---------- interactive playback through ui_curses.c ---------- */

static const int speeds_x4[] = {1, 2, 4, 8, 16, 32, 64}; /* playback speed x 4: 0.25x .. 16x */
#define NSPEED ((int)(sizeof speeds_x4 / sizeof speeds_x4[0]))

static struct {
    bool quit, paused, fog;
    int speed;                /* index into speeds_x4 */
    int focus;                /* player whose side panel / view is shown */
    int64_t last_ms;
    int64_t carry_ms;         /* wall time not yet turned into ticks */
    int32_t seek_to;          /* -1, or a tick to jump to */
    char log[UI_LOG_LINES][UI_LOG_LEN];
    int tone[UI_LOG_LINES];
    int nlog;
} R = {.speed = 2, .seek_to = -1};

static void say(int tone, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(int tone, const char *fmt, ...)
{
    if (R.nlog == UI_LOG_LINES) {
        memmove(R.log[0], R.log[1], sizeof R.log[0] * (UI_LOG_LINES - 1));
        memmove(R.tone, R.tone + 1, sizeof R.tone[0] * (UI_LOG_LINES - 1));
        R.nlog--;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(R.log[R.nlog], UI_LOG_LEN, fmt, ap);
    va_end(ap);
    R.tone[R.nlog++] = tone;
}

static void rname(int r, char out[8])
{
    if (r < 0 || r >= L.map.n)
        snprintf(out, 8, "?");
    else
        snprintf(out, 8, "%c%d", 'a' + r % L.map.w, r / L.map.w + 1);
}

/* What happened this tick, as a spectator sees it (no fog: this is the record). */
static void log_events(const Events *ev, int32_t tick)
{
    char rn[8];
    for (int p = 0; p < L.nplayers; p++)
        if (tick == L.offline_from[p])
            say(TONE_ALERT, "[%d] %c 斷線，從這拍起離線", tick, 'A' + p);
    for (int i = 0; i < ev->n; i++) {
        const Event *e = &ev->ev[i];
        char a = e->a >= 0 ? (char)('A' + e->a) : '?', b = e->b >= 0 ? (char)('A' + e->b) : '?';
        rname(e->region, rn);
        switch (e->type) {
        case EV_FIGHT:
            if (e->a >= 0)
                say(TONE_BAD, "[%d] 交火 %s：%c 勝，戰功 +%d.%02d", tick, rn, a, e->value / CENTI, e->value % CENTI);
            else
                say(TONE_BAD, "[%d] 交火 %s：同歸於盡", tick, rn);
            break;
        case EV_STANDOFF: say(TONE_PLAIN, "[%d] %s 對峙", tick, rn); break;
        case EV_CAPTURE: say(TONE_GOOD, "[%d] %c 佔領 %s", tick, a, rn); break;
        case EV_OBJECT_TAKEN:
            say(TONE_PLAIN, "[%d] %c 在 %s 取得%s", tick, a, rn, e->value == OBJ_RECRUIT ? "人手" : "檔案");
            break;
        case EV_ENDGAME: say(TONE_BAD, "[%d] 收網開始，得分加倍", tick); break;
        case EV_REVEAL_FAIL: say(TONE_ALERT, "[%d] %c 揭曉失敗，退回 %s", tick, a, rn); break;
        case EV_JOIN:
            say(TONE_PLAIN, "[%d] %c %s %c 的聯手（%s）", tick, a, e->value ? "加入" : "被拒於", b, rn);
            break;
        case EV_DEFECT: say(TONE_BAD, "[%d] %c 倒戈（%s）", tick, a, rn); break;
        case EV_LINE_OPEN: say(TONE_LINE, "[%d] %c 和 %c 開密線", tick, a, b); break;
        case EV_LINE_CLOSE: say(TONE_LINE, "[%d] %c 掛斷 %c 的密線", tick, a, b); break;
        case EV_INVALID_CMD: say(TONE_NET, "[%d] %c 的指令 0x%02x 無效，已忽略", tick, a, (unsigned)e->value); break;
        default: break;
        }
    }
}

/* Move the world to tick `to`, from the start if it lies behind us. Logging only near the end. */
static void seek(int32_t to)
{
    Events ev;
    if (to < 0)
        to = 0;
    if (to > L.ticks)
        to = L.ticks;
    if (to < world.tick) {
        restart();
        R.nlog = 0;
        say(TONE_NET, "倒轉到第 %d 拍", to);
    }
    while (world.tick < to) {
        int32_t t = world.tick;
        step(&ev);
        if (to - t <= UI_LOG_LINES)
            log_events(&ev, t);
    }
}

static bool replay_key(int ch)
{
    int32_t ten_s = 10 * TICKS_PER_SEC;
    switch (ch) {
    case ' ': R.paused = !R.paused; return true;
    case '+': case '=': if (R.speed < NSPEED - 1) R.speed++; return true;
    case '-': case '_': if (R.speed > 0) R.speed--; return true;
    case '.': R.paused = true; R.seek_to = world.tick + 1; return true;
    case ',': R.paused = true; R.seek_to = world.tick - 1; return true;
    case ']': R.seek_to = world.tick + ten_s; return true;
    case '[': R.seek_to = world.tick - ten_s; return true;
    case 'v': R.fog = !R.fog; return true;
    case '\t': R.focus = (R.focus + 1) % L.nplayers; return true;
    default: return false;
    }
}

void ui_snapshot(UiSnapshot *s)
{
    int64_t now = now_ms();
    int64_t dt = R.last_ms ? now - R.last_ms : 0;
    R.last_ms = now;
    if (R.seek_to >= 0) {
        seek(R.seek_to);
        R.seek_to = -1;
        R.carry_ms = 0;
    } else if (!R.paused && world.tick < L.ticks) {
        R.carry_ms += dt * speeds_x4[R.speed] / 4;
        int32_t n = (int32_t)(R.carry_ms / TICK_MS);
        R.carry_ms -= (int64_t)n * TICK_MS;
        seek(world.tick + n);
    }

    memset(s, 0, sizeof *s);
    s->phase = world.tick >= L.ticks ? 5 : 4;
    s->world = world;
    s->map = L.map;
    s->params = L.params;
    s->me = R.focus;
    s->n = L.nplayers;
    for (int k = 0; k < L.nplayers; k++)
        snprintf(s->name[k], sizeof s->name[k], "%c", 'A' + k);
    s->waiting_on = -1;
    s->server_alive = true;
    s->replay = true;
    s->no_fog = !R.fog;
    char speed[24];
    int x4 = speeds_x4[R.speed];
    if (x4 % 4)
        snprintf(speed, sizeof speed, "%.2gx", x4 / 4.0);
    else
        snprintf(speed, sizeof speed, "%dx", x4 / 4);
    char who[24];
    snprintf(who, sizeof who, R.fog ? "%c 的視角" : "全知（焦點 %c）", 'A' + R.focus);
    snprintf(s->replay_status, sizeof s->replay_status, " 重播 第 %d/%d 拍 | %s %s | %s | 指紋 %016" PRIx64 " ",
             world.tick, L.ticks, R.paused ? "暫停" : "播放", speed, who, world_fingerprint(&world));
    memcpy(s->log, R.log, sizeof s->log);
    memcpy(s->tone, R.tone, sizeof s->tone);
    s->nlog = R.nlog;
}

/* The replay sends nothing: every command already happened. */
bool ui_queue_move(int from, int count, int dest) { (void)from; (void)count; (void)dest; return false; }
void ui_queue_fire(int region) { (void)region; }
bool ui_queue_join(int region) { (void)region; return false; }
void ui_queue_defect(void) {}
void ui_toggle_allow(int player) { (void)player; }
void ui_call(int player) { (void)player; }
bool ui_send_line(const char *text) { (void)text; return false; }
bool ui_use_watch(int region) { (void)region; return false; }
bool ui_use_tap(int a, int b) { (void)a; (void)b; return false; }
void ui_quit(void) { R.quit = true; }
bool ui_should_exit(void) { return R.quit; }

/* ---------- main ---------- */

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [--check] [--expect HEX] [--until TICK] game.zhlog\n"
            "  (no flags)   watch the match in the terminal (needs 80x24, UTF-8)\n"
            "  --check      run headless; print the final fingerprint and scores\n"
            "  --expect HEX with --check: exit 2 unless the final fingerprint is HEX\n"
            "  --until TICK with --check: stop after TICK ticks\n",
            argv0);
}

int main(int argc, char **argv)
{
    static struct option opts[] = {
        {"check", no_argument, NULL, 'c'},
        {"expect", required_argument, NULL, 'e'},
        {"until", required_argument, NULL, 'u'},
        {"help", no_argument, NULL, 'h'},
        {0, 0, 0, 0},
    };
    bool check = false;
    const char *expect = NULL;
    int32_t until = INT32_MAX;
    int ch;
    while ((ch = getopt_long(argc, argv, "ce:u:h", opts, NULL)) != -1) {
        switch (ch) {
        case 'c': check = true; break;
        case 'e': expect = optarg; break;
        case 'u': until = (int32_t)atol(optarg); break;
        default: usage(argv[0]); return ch == 'h' ? 0 : 1;
        }
    }
    if (optind != argc - 1) {
        usage(argv[0]);
        return 1;
    }
    char err[256];
    if (load_log(argv[optind], err, sizeof err) < 0) {
        fprintf(stderr, "zh-replay: %s\n", err);
        return 1;
    }
    if (check || !isatty(STDOUT_FILENO))
        return run_check(until, expect);

    restart();
    ui_extra_key = replay_key;
    say(TONE_NET, "重播：%d 位玩家，%d 拍。空白暫停，+/- 調速度，v 切換視角", L.nplayers, L.ticks);
    ui_run();
    if (first_gap_tick >= 0)
        fprintf(stderr, "zh-replay: log incomplete: no commands from player %d for tick %d\n", first_gap_player,
                first_gap_tick);
    return 0;
}
