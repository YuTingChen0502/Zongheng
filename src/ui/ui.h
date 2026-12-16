/* ui.h - the seam between the player program and its interface.
 *
 * The UI never touches the live World. Each frame it asks for a snapshot (a copy
 * taken under the client's lock) and it changes the game only by queueing commands,
 * the same queue the bot uses. Swapping ncurses for raylib later means writing a
 * new ui_run(); nothing else in the client changes.
 */
#ifndef ZH_UI_H
#define ZH_UI_H

#include <stdbool.h>

#include "engine.h"

#define UI_LOG_LINES 32
#define UI_LOG_LEN 256
#define UI_EV_RING 256 /* recent engine events, for animation and sound */
#define UI_HIST 512    /* score samples for the end-of-match chart */

enum UiTone { TONE_PLAIN = 0, TONE_GOOD, TONE_BAD, TONE_ALERT, TONE_NET, TONE_LINE };

#define UI_ROUTES 16 /* long-distance orders under way at once */

typedef struct {
    int32_t tick;              /* the tick the event happened in */
    Event e;
} UiEvent;

/* Match statistics, counted from every tick's events (playback.c: ui_stats_feed). */
typedef struct {
    int fights;                /* every fight in the match */
    int won[MAX_P];            /* fights this player's side survived */
    int64_t merit[MAX_P];      /* 戰功 from those fights, CENTI */
    int captures[MAX_P];
    int departs[MAX_P];        /* marches sent */
    int joins[MAX_P];          /* joined someone's alliance */
    int defects[MAX_P];
    int cards[MAX_P];          /* intel cards used */
    int lines[MAX_P];          /* secret lines opened (either end) */
    int peak_units[MAX_P];
    int32_t hist_every;        /* ticks between score samples; doubles when hist[] fills up */
    int nhist;                 /* hist[i] is the score after tick (i + 1) * hist_every */
    int64_t hist[UI_HIST][MAX_P];
} UiStats;

typedef struct {
    int phase;                 /* client state: 0 connecting .. 4 running, 5 ended */
    World world;
    Map map;
    Params params;
    int me, n;
    char name[MAX_P][NAME_LEN + 1];
    int waiting_on;            /* player we are waiting for, -1 if none (network status bar) */
    bool desync;               /* the server reported a fingerprint mismatch (5.8) */
    bool server_alive;
    int peers_up;              /* direct peer connections currently open */
    int rtt[MAX_P];            /* round trip to each peer in ms, -1 if unknown (5.12 status bar) */
    int server_rtt;            /* round trip to the server in ms, -1 if unknown */
    uint32_t relayed;          /* bit k: player k's commands reach us through the server (backup relay, 5.7) */
    int64_t countdown_ms;      /* until tick 0, while the match is about to start */
    char log[UI_LOG_LINES][UI_LOG_LEN];
    int tone[UI_LOG_LINES];
    int nlog;                  /* lines in log[], oldest first */
    /* intel cards (R6.6) */
    uint8_t hand[8];           /* card kinds we know we hold (CARD_WATCH / CARD_TAP) */
    int nhand;                 /* world.hand_count[me] - nhand cards are still on their way */
    bool watched[MAX_R];       /* our watches make these visible */
    int32_t watch_until;       /* latest end tick of our watches, 0 if none */
    struct { int a, b; int32_t until; } tap[4]; /* lines we listen to */
    int ntap;
    /* replay (tools/replay.c): no network, no own units; the bar shows replay_status instead */
    bool replay;
    bool no_fog;               /* spectator view: every region visible */
    char replay_status[192];
    /* everything below was added for the graphical interface; ui_curses.c ignores it */
    UiEvent ev[UI_EV_RING];    /* ev[i % UI_EV_RING] for the last UI_EV_RING of ev_seq events */
    uint32_t ev_seq;           /* events pushed so far */
    uint32_t ev_epoch;         /* changes when the world jumps back (a replay rewinds): drop old effects */
    UiStats stats;
    int8_t march_dest[MAX_MARCH]; /* where our own marches go (only we know before arrival), else -1 */
    /* our long-distance orders (遠征): `count` men on their way to `dest`, the current leg landing at `at` */
    struct { int8_t at, dest; int16_t count; } route[UI_ROUTES];
    int nroute;
    bool need_login;           /* show the login form: no name was given on the command line */
    bool connecting;           /* ui_connect() is trying to reach the server */
    char conn_error[128];      /* why the last ui_connect() failed, "" if it didn't */
    char def_name[NAME_LEN + 1], def_server[80];
    /* lobby (MSG_LOBBY), before the match is set up; lobby_seats 0 until the server says */
    int lobby_seats, lobby_n, lobby_preset;
    uint32_t lobby_ticks;      /* 0 = the preset's length */
    int lobby_map, lobby_map_max; /* room_maps[] id (LOBBY_MAP_FIXED: set on the server's command line), its most seats */
    char lobby_name[MAX_P][NAME_LEN + 1];
    uint8_t lobby_pick[MAX_P];                 /* nation (HQ digit) each has picked, 0 = any */
    int lobby_nnations;                        /* 0: the map has no nations to pick */
    uint8_t lobby_nation_digit[MAX_P];
    char lobby_nation[MAX_P][NATION_LEN + 1];
    bool can_replay;           /* the match ended and ui_replay_start() can show it again */
    bool local_replay;         /* a player watching their own match again (ui_replay_stop() returns) */
    int32_t replay_ticks;      /* match length, for the timeline */
    bool replay_paused;
    int replay_speed_x4;       /* playback speed x 4 */
    /* voice line (R6.4, P1, experimental) */
    bool voice_on;             /* our microphone goes to the other end of our line */
    bool spectator;            /* zh-replay --watch: a live match, not a recording */
} UiSnapshot;

/* Final points: the ranking at the end. */
static inline int64_t ui_final_score(const UiSnapshot *s, int k)
{
    return s->world.score[k];
}

/* Provided by the client. */
void ui_snapshot(UiSnapshot *s);
/* Send `count` men from `from` to `dest`: a neighbour, or any castle a route through our own castles
 * reaches (engine_route): then the client marches it one leg at a time, finding the way again at every
 * stop, and stops in the castle it is in when the way forward is gone. */
bool ui_queue_move(int from, int count, int dest);
/* R4.2: join `leader`'s side in `region` (now if we stand there, else when we arrive); leader < 0: the
 * strongest other side there. */
bool ui_queue_join(int region, int leader);
void ui_queue_defect(void);              /* R4.7 */
void ui_toggle_allow(int player);        /* R4.1 */
void ui_call(int player);                /* R6.4: open a line, or hang up if already on one with them */
bool ui_send_line(const char *text);     /* text to whoever we are on a line with */
bool ui_use_watch(int region);          /* R6.6 監視 */
bool ui_use_tap(int a, int b);           /* R6.6 監聽 */
bool ui_voice(void);                     /* R6.4 voice line: microphone on/off; false if not possible */
void ui_quit(void);
void ui_pick_nation(int digit);         /* lobby: start from this capital (HQ digit), 0 = any */
bool ui_should_exit(void);
/* Connect to `server` ("host" or "host:port") as `name`, in the background; progress and errors
 * show in the snapshot. The graphical interface calls it from its login form. */
bool ui_connect(const char *name, const char *server);
/* Stop the current match or connection and reset the client to CONNECTING, ready for ui_connect(). */
void ui_reset(void);
/* After the match: play it again from the client's own record, and back to the results. */
bool ui_replay_start(void);
void ui_replay_stop(void);

/* Optional extra key handler, tried before the interface's own keys; returns true if it
 * used the key. The replay tool installs one for its playback controls; the client leaves it NULL. */
extern bool (*ui_extra_key)(int ch);
/* Optional: jump a replay to this tick (the graphical timeline). NULL outside a replay. */
extern void (*ui_seek)(int32_t tick);

/* Provided by the interface (ui_curses.c or gui/). Runs on the main thread until the player quits
 * or the client finishes; returns 0. */
int ui_run(void);
extern const bool ui_needs_tty; /* true: only start the interface on a terminal */
extern const char *ui_font;     /* --font: a font file for the graphical interface, or NULL */

#endif
