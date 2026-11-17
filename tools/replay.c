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
 *
 * Single-threaded: the interface calls ui_snapshot() every frame and the replay
 * (client/playback.c) advances inside it, so there is nothing to lock.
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
#include "playback.h"
#include "proto.h"
#include "ui.h"

/* ---------- the log ---------- */

static Playback *PB;
static long records, dropped;
static uint64_t log_seed;
static bool quit;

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
    if (get_u(f, 1, &v) < 0 || (version = (uint8_t)v) < 1 || version > 2) {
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
        if (player & 0x80) { /* offline marker (5.7) */
            if (len == 0 && tick <= INT32_MAX)
                pb_set_offline(PB, (int)(player & 0x7f), (int32_t)tick);
            continue;
        }
        uint32_t t;
        Cmd cmds[MAX_CMDS];
        uint8_t n;
        if (player >= nplayers || proto_decode_tick(buf, (size_t)len, &t, cmds, &n, MAX_CMDS) < 0 ||
            t != tick || t >= (uint32_t)params.match_ticks) {
            dropped++; /* commands for after the end, or garbage: no client ever ran them */
            continue;
        }
        /* a duplicate is ignored; X sent it, so the content is the same */
        if (pb_set_cmds(PB, (int32_t)t, (int)player, cmds, n) < 0) {
            snprintf(err, errlen, "out of memory");
            goto out;
        }
    }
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
               pb_offline_from(PB, k) != INT32_MAX ? " (offline)" : "");
}

static int run_check(int32_t until, const char *expect)
{
    Events ev;
    pb_restart(PB);
    const World *w = pb_world(PB);
    while (w->tick < pb_ticks(PB) && w->tick < until)
        pb_step(PB, &ev);
    uint64_t fp = world_fingerprint(w);
    printf("replay: %d players, seed %016" PRIx64 ", %ld records, tick %d/%d, fingerprint %016" PRIx64 "\n",
           pb_players(PB), log_seed, records, w->tick, pb_ticks(PB), fp);
    for (int k = 0; k < pb_players(PB); k++)
        if (pb_offline_from(PB, k) != INT32_MAX)
            printf("  %c offline from tick %d\n", 'A' + k, pb_offline_from(PB, k));
    print_scores();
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

/* ---------- interactive playback through the interface ---------- */

static bool replay_key(int ch) { return pb_key(PB, ch); }
static void replay_seek(int32_t tick) { pb_seek(PB, tick); }

void ui_snapshot(UiSnapshot *s) { pb_snapshot(PB, s); }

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
            "  (no flags)   watch the match in the terminal (needs 80x24, UTF-8)\n"
            "  --check      run headless; print the final fingerprint and scores\n"
            "  --expect HEX with --check: exit 2 unless the final fingerprint is HEX\n"
            "  --until TICK with --check: stop after TICK ticks\n"
            "  --font FILE  font for the graphical interface (zh-replay-gui)\n",
            argv0);
}

int main(int argc, char **argv)
{
    static struct option opts[] = {
        {"check", no_argument, NULL, 'c'},
        {"expect", required_argument, NULL, 'e'},
        {"until", required_argument, NULL, 'u'},
        {"font", required_argument, NULL, 'F'},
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
        case 'F': ui_font = optarg; break;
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
