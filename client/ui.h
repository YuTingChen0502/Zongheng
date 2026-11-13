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

enum UiTone { TONE_PLAIN = 0, TONE_GOOD, TONE_BAD, TONE_ALERT, TONE_NET, TONE_LINE };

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
} UiSnapshot;

/* Provided by the client. */
void ui_snapshot(UiSnapshot *s);
bool ui_queue_move(int from, int count, int dest);
void ui_queue_fire(int region);
/* R4.2: join the strongest other side in `region` (now if we stand there, else when we arrive). */
bool ui_queue_join(int region);
void ui_queue_defect(void);              /* R4.7 */
void ui_toggle_allow(int player);        /* R4.1 */
void ui_call(int player);                /* R6.4: open a line, or hang up if already on one with them */
bool ui_send_line(const char *text);     /* text to whoever we are on a line with */
bool ui_use_watch(int region);          /* R6.6 監視 */
bool ui_use_tap(int a, int b);           /* R6.6 監聽 */
void ui_quit(void);
bool ui_should_exit(void);

/* Optional extra key handler, tried before the interface's own keys; returns true if it
 * used the key. The replay tool installs one for its playback controls; the client leaves it NULL. */
extern bool (*ui_extra_key)(int ch);

/* Provided by the interface (ui_curses.c). Runs on the main thread until the player quits
 * or the client finishes; returns 0. */
int ui_run(void);

#endif
