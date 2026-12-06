/* replay.c - play a recorded match back from the server's command log (design doc 5.12)
 *
 * The server stores the seed, the parameters, the map and every player's commands for
 * every tick (plus "offline from tick t" markers, 5.7). Feeding exactly those inputs to
 * the same engine_step() the players ran reproduces the match tick for tick, so the
 * final fingerprint must equal the one the players reported. That makes the log useful
 * for chasing desyncs (5.8) and for showing a recorded conflict at the demo.
 *
 *   zh-replay game.zhlog                    watch it in the ncurses interface (zh-replay-gui: in a window)
 *   zh-replay --check game.zhlog            run it headless, print fingerprint and scores
 *   zh-replay --check --expect HEX file     ... and exit 2 unless the fingerprint is HEX
 *   zh-replay --check --until T file        stop after tick T (bisecting a desync)
 *   zh-replay --highlights file             list the moments worth showing (fights, defects, drops...) by tick
 *   zh-replay --watch HOST[:PORT]           watch a match live as a spectator (5.12, P1): no fog,
 *                                           nothing sent but heartbeats, nobody waits for us
 *   zh-replay --watch HOST --check          ... headless: follow it to the end, then print as above
 *
 * Single-threaded: the interface calls ui_snapshot() every frame and the replay
 * (src/ui/playback.c) advances inside it, so there is nothing to lock.
 */
#include <errno.h>
#include <getopt.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/select.h>
#include <unistd.h>

#include "bot_brain.h"
#include "engine.h"
#include "mission.h"
#include "frame.h"
#include "map.h"
#include "net.h"
#include "params.h"
#include "playback.h"
#include "proto.h"
#include "ui.h"

/* ---------- the log ---------- */

static Playback *PB;
static long records, dropped;
static uint64_t log_seed;
static bool quit;
static Mission missions[MAX_P];
static bool have_missions;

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

/* Read a .zhlog written by server.c (format in log_open there) into PB. Returns 0 or -1 with a message in err. */
static int load_log(const char *path, char *err, size_t errlen)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err, errlen, "%s: %s", path, strerror(errno));
        return -1;
    }
    char magic[6];
    uint64_t v, seed;
    uint8_t version, nplayers, preset;
    static char map_text[MAP_TEXT_MAX + 1];
    Map map;
    Params params;
    int rc = -1;
    if (get(f, magic, 6) < 0 || memcmp(magic, "ZHLOG1", 6) != 0) {
        snprintf(err, errlen, "%s: not a 縱橫 command log", path);
        goto out;
    }
    if (get_u(f, 1, &v) < 0 || (version = (uint8_t)v) < 1 || version > 3) {
        snprintf(err, errlen, "log version %u not supported", (unsigned)v);
        goto out;
    }
    if (get_u(f, 1, &v) < 0 || (nplayers = (uint8_t)v) < 1 || nplayers > MAX_P) {
        snprintf(err, errlen, "bad player count");
        goto out;
    }
    if (get_u(f, 1, &v) < 0 || (preset = (uint8_t)v) > PRESET_STANDARD) {
        snprintf(err, errlen, "bad preset");
        goto out;
    }
    if (get_u(f, 4, &v) < 0)
        goto trunc;
    uint32_t match_ticks_hdr = (uint32_t)v;
    if (get_u(f, 8, &seed) < 0 || get_u(f, 2, &v) < 0 || v > MAP_TEXT_MAX || get(f, map_text, (size_t)v) < 0)
        goto trunc;
    map_text[v] = '\0';
    char merr[128];
    if (map_parse_grid(&map, map_text, nplayers, merr, sizeof merr) < 0) {
        snprintf(err, errlen, "bad map in log: %s", merr);
        goto out;
    }
    /* the same parameters every client derived from the game setup */
    if (preset == PRESET_STANDARD)
        params_standard(&params, nplayers);
    else
        params_short(&params, nplayers);
    if (match_ticks_hdr)
        params.match_ticks = (int)match_ticks_hdr;
    log_seed = seed;
    PB = pb_new(&map, &params, seed, nplayers);
    if (!PB) {
        snprintf(err, errlen, "out of memory");
        goto out;
    }

    /* records: tick u32 | player u8 | len u16 | tick-command payload */
    for (;;) {
        uint64_t tick, player, len;
        if (get_u(f, 4, &tick) < 0)
            break; /* clean end of file */
        static uint8_t buf[FRAME_MAX_PAYLOAD];
        if (get_u(f, 1, &player) < 0 || get_u(f, 2, &len) < 0 || len > sizeof buf || get(f, buf, (size_t)len) < 0) {
            /* the server died mid-write: keep what we have; the gap check will say where it stops */
            fprintf(stderr, "zh-replay: warning: log cut off after %ld records\n", records);
            break;
        }
        records++;
        if ((player & 0xE0) == LOG_MISSION) { /* the secret missions, written at the end (R1.6) */
            int k = (int)(player & 0x1F);
            if (k < MAX_P && len == 2) {
                missions[k].kind = buf[0];
                missions[k].arg = buf[1];
                have_missions = true;
            }
            continue;
        }
        /* offline (0x80|p) and online (0x40|p, log v3) markers, or commands; a duplicate is ignored
         * (X sent it, so the content is the same) and garbage is dropped */
        int r = pb_add_record(PB, (uint32_t)tick, (uint8_t)player, buf, (uint16_t)len);
        if (r < 0) {
            snprintf(err, errlen, "out of memory");
            goto out;
        }
        dropped += r; /* commands for after the end, or garbage: no client ever ran them */
    }
    if (have_missions)
        pb_set_missions(PB, missions, nplayers);
    rc = 0;
    goto out;
trunc:
    snprintf(err, errlen, "%s: truncated after %ld records", path, records);
out:
    fclose(f);
    return rc;
}

/* ---------- running it ---------- */

static void print_scores(void)
{
    const World *w = pb_world(PB);
    for (int k = 0; k < pb_players(PB); k++)
        printf("  %c score %" PRId64 ".%02" PRId64 " units %d%s\n", 'A' + k, w->score[k] / CENTI,
               w->score[k] % CENTI, engine_total_units(w, k),
               w->offline[k] ? " (offline)" : pb_was_offline(PB, k) ? " (rejoined)" : "");
}

static bool highlights; /* --highlights: list the moments worth showing, with their ticks */

/* One line per notable event, so a demo can jump straight to it (`]` in the viewer, or --until). */
static void print_highlights(const Events *ev, int32_t t)
{
    char rn[8];
    for (int k = 0; k < pb_players(PB); k++) {
        if (pb_mark(PB, k, t, false))
            printf("  tick %5d  %c offline from here (5.7)\n", t, 'A' + k);
        if (pb_mark(PB, k, t, true))
            printf("  tick %5d  %c back in the match (rejoin)\n", t, 'A' + k);
    }
    for (int i = 0; i < ev->n; i++) {
        const Event *e = &ev->ev[i];
        char a = e->a >= 0 ? (char)('A' + e->a) : '?', b = e->b >= 0 ? (char)('A' + e->b) : '?';
        if (e->region >= 0)
            bot_region_name(pb_map(PB), e->region, rn);
        else
            snprintf(rn, sizeof rn, "-");
        switch (e->type) {
        case EV_FIGHT: printf("  tick %5d  fight in %s, winner %c\n", t, rn, e->a >= 0 ? a : '-'); break;
        case EV_STANDOFF: printf("  tick %5d  standoff in %s\n", t, rn); break;
        case EV_DEFECT: printf("  tick %5d  %c defects in %s\n", t, a, rn); break;
        case EV_JOIN: printf("  tick %5d  %c %s %c in %s\n", t, a, e->value ? "joins" : "is refused by", b, rn); break;
        case EV_REVEAL_FAIL: printf("  tick %5d  %c failed a reveal, back to %s\n", t, a, rn); break;
        case EV_ENDGAME: printf("  tick %5d  endgame: points doubled\n", t); break;
        default: break;
        }
    }
}

static int run_check(int32_t until, const char *expect)
{
    Events ev;
    pb_restart(PB);
    const World *w = pb_world(PB);
    if (highlights)
        printf("highlights:\n");
    while (w->tick < pb_ticks(PB) && w->tick < until) {
        int32_t t = w->tick;
        pb_step(PB, &ev);
        if (highlights)
            print_highlights(&ev, t);
    }
    uint64_t fp = world_fingerprint(w);
    printf("replay: %d players, seed %016" PRIx64 ", %ld records, tick %d/%d, fingerprint %016" PRIx64 "\n",
           pb_players(PB), log_seed, records, w->tick, pb_ticks(PB), fp);
    for (int k = 0; k < pb_players(PB); k++)
        for (int32_t t = 0; t < pb_ticks(PB); t++) {
            if (pb_mark(PB, k, t, false))
                printf("  %c offline from tick %d\n", 'A' + k, t);
            if (pb_mark(PB, k, t, true))
                printf("  %c back from tick %d\n", 'A' + k, t);
        }
    print_scores();
    for (int k = 0; have_missions && k < pb_players(PB); k++) {
        char text[64];
        mission_text(pb_map(PB), &missions[k], text, sizeof text);
        printf("  %c mission: %s -> %s\n", 'A' + k, text,
               w->tick < pb_ticks(PB) ? "match not over"
               : mission_done(w, pb_map(PB), pb_players(PB), k, &missions[k]) ? "DONE" : "not done");
    }
    int32_t gt;
    int gp;
    if (pb_gap(PB, &gt, &gp)) {
        printf("replay: INCOMPLETE log: no commands from player %d for tick %d\n", gp, gt);
        return 1;
    }
    if (expect) {
        uint64_t want = strtoull(expect, NULL, 16);
        printf("replay: fingerprint %s\n", fp == want ? "MATCHES" : "DIFFERS");
        return fp == want ? 0 : 2;
    }
    return 0;
}

/* ---------- live: a spectator (5.12, P1) ----------
 * The server sends the setup (without addresses), the command log so far, then every record as
 * it logs it, and at the end the missions and MSG_END. We only send heartbeats. */

static int srv_fd = -1;
static FrameReader srv_rd;
static bool live, live_ended, live_lost;
static int64_t live_hb;

static void on_live_setup(const uint8_t *p, uint16_t len)
{
    static SetupMsg s;
    char merr[128];
    static Map map;
    Params params;
    if (proto_decode_setup(p, len, &s) < 0 || map_parse_grid(&map, s.map_text, s.nplayers, merr, sizeof merr) < 0) {
        fprintf(stderr, "zh-replay: bad game setup from the server\n");
        live_lost = true;
        return;
    }
    if (!PB) {
        if (s.preset == PRESET_STANDARD)
            params_standard(&params, s.nplayers);
        else
            params_short(&params, s.nplayers);
        if (s.match_ticks)
            params.match_ticks = (int)s.match_ticks;
        log_seed = s.seed;
        PB = pb_new(&map, &params, s.seed, s.nplayers);
        if (!PB) {
            fprintf(stderr, "zh-replay: out of memory\n");
            live_lost = true;
            return;
        }
        pb_set_live(PB, true);
        pb_say(PB, TONE_NET, "觀戰：%d 位玩家，沒有迷霧。空白暫停，v 切換視角，Tab 換玩家", s.nplayers);
    }
    for (int k = 0; k < s.nplayers; k++) /* again after a mesh timeout: reseated players have new names */
        pb_set_name(PB, k, s.name[k]);
}

static void on_live_message(uint8_t type, const uint8_t *p, uint16_t len)
{
    switch (type) {
    case MSG_GAME_SETUP:
        on_live_setup(p, len);
        return;
    case MSG_CMD_LOG:
        for (size_t off = 0; PB && off < len;) {
            uint32_t tick;
            uint8_t player;
            const uint8_t *pay;
            uint16_t plen;
            int used = proto_decode_log_rec(p + off, len - off, &tick, &player, &pay, &plen);
            if (used < 0)
                break;
            records++;
            if (pb_add_record(PB, tick, player, pay, plen) < 0) {
                fprintf(stderr, "zh-replay: out of memory\n");
                live_lost = true;
                return;
            }
            off += (size_t)used;
        }
        return;
    case MSG_MISSIONS:
        if (PB && len == 1 + 2 * p[0] && p[0] == pb_players(PB)) {
            for (int k = 0; k < p[0]; k++) {
                missions[k].kind = p[1 + 2 * k];
                missions[k].arg = p[2 + 2 * k];
            }
            have_missions = true;
            pb_set_missions(PB, missions, p[0]);
        }
        return;
    case MSG_END:
        live_ended = true;
        if (PB)
            pb_say(PB, TONE_NET, "本局結束：所有玩家的指紋%s", len == 1 && p[0] ? "一致" : "不一致！");
        return;
    case MSG_REFUSED:
        fprintf(stderr, "zh-replay: the server refused us: %.*s\n", (int)len, (const char *)p);
        if (PB)
            pb_say(PB, TONE_BAD, "server 拒絕觀戰：%.*s", (int)len, (const char *)p);
        live_lost = true;
        return;
    default:
        return; /* MSG_START, heartbeat echoes: nothing to do */
    }
}

/* Read whatever the server sent, waiting at most `ms`; keep our heartbeat going. */
static void live_poll(int ms)
{
    if (srv_fd < 0)
        return;
    int64_t now = now_ms();
    if (now - live_hb >= 1000) {
        frame_send(srv_fd, MSG_HEARTBEAT, NULL, 0);
        live_hb = now;
    }
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(srv_fd, &rs);
    struct timeval tv = {ms / 1000, (ms % 1000) * 1000};
    if (select(srv_fd + 1, &rs, NULL, NULL, &tv) <= 0)
        return;
    if (frame_reader_fill(&srv_rd, srv_fd) <= 0) {
        close(srv_fd);
        srv_fd = -1;
        if (!live_ended && PB)
            pb_say(PB, TONE_BAD, "和 server 的連線斷了");
        live_lost = !live_ended;
        return;
    }
    uint8_t type;
    const uint8_t *p;
    uint16_t len;
    while (frame_reader_next(&srv_rd, &type, &p, &len))
        on_live_message(type, p, len);
}

static int live_connect(const char *spec)
{
    char host[128];
    uint16_t port = 7700;
    snprintf(host, sizeof host, "%s", spec);
    char *colon = strrchr(host, ':');
    if (colon) {
        *colon = '\0';
        port = (uint16_t)atoi(colon + 1);
    }
    srv_fd = net_connect(host, port);
    if (srv_fd < 0) {
        fprintf(stderr, "zh-replay: cannot reach the server at %s:%u\n", host, (unsigned)port);
        return -1;
    }
    frame_reader_init(&srv_rd);
    uint8_t v[2] = {PROTO_VERSION >> 8, PROTO_VERSION & 0xff};
    frame_send(srv_fd, MSG_SPECTATE, v, 2);
    live = true;
    live_hb = now_ms();
    return 0;
}

/* ---------- interactive playback through the interface ---------- */

static bool replay_key(int ch) { return PB && pb_key(PB, ch); }
static void replay_seek(int32_t tick) { if (PB) pb_seek(PB, tick); }

void ui_snapshot(UiSnapshot *s)
{
    if (live)
        live_poll(0);
    if (!PB) { /* a spectator before the match is set up */
        memset(s, 0, sizeof *s);
        s->phase = 1;
        s->spectator = true;
        return;
    }
    pb_snapshot(PB, s);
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
bool ui_voice(void) { return false; }
bool ui_connect(const char *name, const char *server) { (void)name; (void)server; return false; }
bool ui_replay_start(void) { return false; }
void ui_replay_stop(void) {}
void ui_quit(void) { quit = true; }
bool ui_should_exit(void) { return quit; }

/* ---------- main ---------- */

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [--check] [--expect HEX] [--until TICK] game.zhlog\n"
            "       %s --watch HOST[:PORT] [--check] [--expect HEX]\n"
            "  (no flags)   watch the match in the terminal (needs 80x24, UTF-8)\n"
            "  --check      run headless; print the final fingerprint and scores\n"
            "  --expect HEX with --check: exit 2 unless the final fingerprint is HEX\n"
            "  --until TICK with --check: stop after TICK ticks\n"
            "  --highlights with --check: list fights, standoffs, joins, defects, drops and rejoins by tick\n"
            "  --watch HOST watch a match live as a spectator (no fog; the players never wait for us)\n"
            "  --font FILE  font for the graphical interface (zh-replay-gui)\n",
            argv0, argv0);
}

int main(int argc, char **argv)
{
    static struct option opts[] = {
        {"check", no_argument, NULL, 'c'},
        {"expect", required_argument, NULL, 'e'},
        {"until", required_argument, NULL, 'u'},
        {"font", required_argument, NULL, 'F'},
        {"watch", required_argument, NULL, 'w'},
        {"highlights", no_argument, NULL, 'H'},
        {"help", no_argument, NULL, 'h'},
        {0, 0, 0, 0},
    };
    signal(SIGPIPE, SIG_IGN); /* a spectator's server may go away mid-write */
    bool check = false;
    const char *expect = NULL, *watch = NULL;
    int32_t until = INT32_MAX;
    int ch;
    while ((ch = getopt_long(argc, argv, "ce:u:h", opts, NULL)) != -1) {
        switch (ch) {
        case 'c': check = true; break;
        case 'e': expect = optarg; break;
        case 'u': until = (int32_t)atol(optarg); break;
        case 'F': ui_font = optarg; break;
        case 'w': watch = optarg; break;
        case 'H': highlights = check = true; break;
        default: usage(argv[0]); return ch == 'h' ? 0 : 1;
        }
    }
    if (optind != argc - (watch ? 0 : 1)) {
        usage(argv[0]);
        return 1;
    }
    if (watch) {
        if (live_connect(watch) < 0)
            return 1;
        if (check || (ui_needs_tty && !isatty(STDOUT_FILENO))) { /* follow it to the end, then check */
            while (!live_ended && !live_lost)
                live_poll(200);
            if (!PB)
                return 1;
            printf("spectator: match %s\n", live_ended ? "over" : "lost before the end");
            return run_check(until, expect);
        }
        ui_extra_key = replay_key;
        ui_seek = replay_seek;
        ui_run();
        if (srv_fd >= 0)
            close(srv_fd);
        pb_free(PB);
        return 0;
    }
    char err[256];
    if (load_log(argv[optind], err, sizeof err) < 0) {
        fprintf(stderr, "zh-replay: %s\n", err);
        return 1;
    }
    if (check || (ui_needs_tty && !isatty(STDOUT_FILENO)))
        return run_check(until, expect);

    pb_restart(PB);
    ui_extra_key = replay_key;
    ui_seek = replay_seek;
    pb_say(PB, TONE_NET, "重播：%d 位玩家，%d 拍。空白暫停，+/- 調速度，v 切換視角", pb_players(PB), pb_ticks(PB));
    ui_run();
    int32_t gt;
    int gp;
    if (pb_gap(PB, &gt, &gp))
        fprintf(stderr, "zh-replay: log incomplete: no commands from player %d for tick %d\n", gp, gt);
    pb_free(PB);
    return 0;
}
