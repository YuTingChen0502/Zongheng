/* client.h - shared by the player program's source files (design doc 5.2, 5.6, 5.10, 5.11)
 *
 * Client G is the state the network, tick and interface threads share, under G.mx.
 * See main.c for the overview.
 */
#ifndef ZH_CLIENT_H
#define ZH_CLIENT_H

#include <errno.h>
#include <getopt.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "buf.h"
#include "cmdlog.h"
#include "engine.h"
#include "frame.h"
#include "net.h"
#include "params.h"
#include "playback.h"
#include "proto.h"
#include "ui.h"

#define WINDOW 64            /* ticks of commands we can buffer ahead */
#define HEARTBEAT_MS 1000
#define PEER_CONNECT_MS 1000 /* give up on a peer address well inside the server's 3 s heartbeat timeout */
#define END_WAIT_MS 3000
#define REDIAL_MS 2000       /* while meshing, try the peers we still miss again this often */
#define PING_MS 1000         /* latency probes to every peer and the server (5.12 status bar) */
#define VOICE_CHUNK 800       /* bytes of audio per MSG_VOICE: 0.1 s at 8 kHz mu-law */
#define VOICE_IDLE_MS 2000    /* stop the player after this long without voice */
#define SERVER MAX_P         /* index of the server in send_mx[] */

typedef enum { C_CONNECTING, C_WAIT_SETUP, C_MESHING, C_READY, C_RUNNING, C_ENDED } CState;
extern const char *const cstate_name[];

typedef struct {
    int fd;
    int id;                  /* -1 until HELLO arrives */
    uint8_t epoch;           /* the mesh round it dialed us in (HELLO) */
    int promoted_to;         /* after promotion: the peer id, for frames read along with the HELLO */
    FrameReader *rd;
} Pending;

typedef struct {
    pthread_mutex_t mx;
    pthread_cond_t cv;
    CState state;

    /* options */
    bool quiet, bot;
    bool autoplay;           /* --autoplay: the bot plays while the interface watches (demos, tests) */
    char name[NAME_LEN + 1];
    char server_host[64];
    uint16_t server_port;

    /* sockets */
    int server_fd;
    FrameReader *server_rd;
    bool server_alive;
    int listen_fd;
    uint16_t listen_port;
    int peer_fd[MAX_P];
    FrameReader *peer_rd[MAX_P];
    Pending pending[MAX_P];
    pthread_mutex_t send_mx[MAX_P + 1];

    /* game */
    SetupMsg setup;
    int me, n;
    Map map;
    Params params;
    World world;

    /* command buffer, indexed by tick % WINDOW */
    int32_t slot_tick[WINDOW];
    bool have[WINDOW][MAX_P];
    Cmd cmds[WINDOW][MAX_P][MAX_CMDS];
    uint8_t ncmd[WINDOW][MAX_P];

    int32_t cur_tick;        /* next tick to compute */

    /* outgoing commands: the UI and the bot push here, the tick thread drains (one queue for all inputs) */
    Cmd queue[MAX_CMDS];
    int nqueue;
    uint16_t next_depart_id;
    Rng local_rng;           /* private randomness (nonces, bot choices); never the shared World.rng */
    struct {
        bool used;
        uint16_t id;
        uint8_t dest;
        uint8_t nonce[NONCE_LEN];
        int32_t reveal_tick; /* -1 until the departure is scheduled */
        uint8_t from;
        bool delivered;      /* destination already handed to the server for a watch (5.5) */
    } reveal[MAX_MARCH];
    struct {                 /* long-distance orders (遠征): one adjacent march per leg (tick_thread.c) */
        bool used;
        uint16_t leg;        /* depart id of the leg under way */
        int32_t lands;       /* the leg's arrival tick, -1 until it is scheduled */
        uint8_t at, dest;    /* the leg lands at `at`; the order ends at `dest` */
        uint16_t count;
    } route[UI_ROUTES];
    int64_t start_at;        /* local monotonic time of tick 0 */
    pthread_t tick_th;
    bool tick_started, tick_done, end_received, quit;
    int64_t done_at;
    int stat_fights, stat_joins, stat_defects, stat_lines; /* events seen, for the itest summary */

    /* disconnect handling (5.7) */
    int32_t offline_from[MAX_P]; /* first offline tick per player (R7.4), INT32_MAX while online */
    int32_t online_from[MAX_P];  /* tick a player came (or comes) back on, INT32_MAX if never */
    bool frozen[MAX_P];          /* under command query or offline: its tick commands are no longer accepted */
    int32_t test_drop_at;        /* test hook: vanish at this tick after a partial send, -1 = off */
    bool test_no_mesh;           /* test hook: never link with peers (a player behind a firewall) */
    int32_t test_cut_at;         /* test hook: at this tick cut the link to one peer for good, -1 = off */
    int test_cut_peer;           /* the peer cut off (-1 until then); its link is never accepted again */
    uint32_t relayed;            /* peers whose commands reach us through the server (backup relay) */
    int32_t test_corrupt_at;     /* test hook: spoil our own world at this tick (a desync), -1 = off */

    /* resync (5.8, P1): our worlds at the last fingerprint ticks, and every input we ran lately */
    struct { int32_t tick; World w; } snap[4];
    int32_t in_tick[WINDOW];
    TickInput in_hist[WINDOW];
    uint8_t *resync_buf;         /* a correct world from the server, applied by the tick thread */
    uint16_t resync_len;
    int resyncs;

    /* meshing (5.6) and latency (5.12) */
    int mesh_sent;               /* links bitmask last reported with MSG_MESH_STATUS, -1 = none yet */
    int64_t last_dial;
    int rtt[MAX_P];              /* round trip to each peer in ms, smoothed; -1 = not measured */
    int server_rtt;
    int64_t last_ping;
    bool refused;                /* the server turned us away; the reason is in conn_error */

    /* rejoin (P1): we are coming back into a running match */
    bool rejoining;
    int32_t rejoin_at;           /* ticks before this come from the server's log; INT32_MAX until announced */
    int32_t catchup_to;          /* say we are caught up once we computed this tick (welcome) */
    bool ready_sent;
    CmdLog *hist;                /* the server's command log, for the ticks before rejoin_at */

    /* intel cards (R6.6, 5.5) */
    uint8_t hand[8];         /* kinds the server told us, oldest first */
    int nhand;
    uint8_t card_q[MAX_CMDS][3]; /* kind, a, b for each CMD_CARD in the queue, in order */
    int ncard_q;
    struct { uint64_t regions; int32_t from, until; } notice[16]; /* someone watches these: deliver */
    struct { uint64_t regions; int32_t until; } mywatch[4];       /* our own watches */
    struct { int8_t a, b; int32_t until; } mytap[4];              /* lines we listen to */
    int32_t copy_until[MAX_P]; /* our line with this player is tapped: copy it to the server until then */
    int stat_cards, stat_intel; /* cards used; watch results and tapped lines received */

    /* voice line (R6.4, P1, experimental; extras.c) */
    pid_t voice_rec_pid, voice_play_pid; /* -1 when not running */
    int voice_rec_fd, voice_play_fd;
    int voice_to;                /* who our microphone goes to */
    uint16_t voice_seq;
    int64_t voice_last;          /* last voice frame played */
    int voice_sent, voice_heard; /* bytes, for the itest summary */
    bool test_voice, voice_tried; /* test hook: start the microphone on the first line */

    /* LLM player (P2; llm.c) */
    bool llm;                    /* --llm: Claude decides, the built-in bot covers while calls fail */
    bool llm_ok;                 /* the last call worked */
    int llm_calls, llm_fails, llm_actions;

    /* interface */
    bool ui;
    int waiting_on;
    bool desync;
    pthread_mutex_t log_mx;  /* own lock: say() is called with and without G.mx held */
    char log[UI_LOG_LINES][UI_LOG_LEN];
    int tone[UI_LOG_LINES];
    int nlog;
    int64_t line_last;       /* last message on our secret line, for the idle hang-up (R6.4) */
    int line_seen;           /* who we were on a line with, to notice a new call */

    /* graphical interface (ui.h additions) */
    UiEvent ring[UI_EV_RING];  /* every tick's events, for animation and sound */
    uint32_t ev_seq;
    uint32_t ev_epoch;         /* bumped on ui_reset() so effects drop the previous match */
    UiStats stats;
    Playback *rec;           /* every TickInput we ran, so the player can watch the match again */
    bool rec_failed;         /* out of memory while recording: no replay */
    bool replay_mode;        /* ui_snapshot shows the recording instead of the live world */
    bool login;              /* no --name given: the window asks for it first */
    bool connecting, net_started;
    bool net_stop;           /* stop net_th/tick_th for ui_reset() without quitting the window */
    bool rematch_wait;       /* give the host longer to open the next room when reconnecting */
    char conn_error[128];
    LobbyMsg lobby;          /* MSG_LOBBY: who is in the room before the match */
    pthread_t net_th;
    bool net_th_live;        /* net_th was started and not joined yet */
} Client;

extern Client G; /* shared by the threads; protected by G.mx (5.11) */



/* main.c */
void log_line(int tone, const char *text);
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void set_state(CState s);
void anomaly(const char *from, uint8_t type);
void send_dest(int dest, uint8_t type, const void *p, uint16_t len);
void send_server(uint8_t type, const void *p, uint16_t len);
int store_cmds(int player, uint32_t tick, const Cmd *cmds, uint8_t n);
bool counts(int p, int32_t t);
int missing_for(int32_t t);

/* bot.c */
int strongest_other(int r, int me, int *size);
void queue_cmd(const Cmd *c);
void queue_join(int leader, int region);
void bot_think(void);

/* tick_thread.c */
bool queue_move(int from, int count, int dest);
bool queue_route(int from, int count, int dest); /* a neighbour, or the first leg of a 遠征 */
void region_name(int r, char out[REGION_NAME_LEN]);
void *tick_main(void *arg);

/* intel.c */
bool queue_card(int kind, int a, int b);
void card_sent(int32_t exec);
uint64_t watched_at(int32_t t);
void apply_watch(View *v, int32_t t);
void intel_after_step(int32_t t, const Events *ev);
void on_intel(uint8_t type, const uint8_t *p, uint16_t len);

/* net_thread.c */
void resend_own(int p);
void dial_peer(int j);
void heartbeat(void);
void net_loop(void);
void *net_main(void *arg);

/* rejoin.c */
void on_rejoin(const uint8_t *p, uint16_t len);
void on_cmd_log(const uint8_t *p, uint16_t len);

/* extras.c */
bool voice_toggle(void);
void voice_read(void);
void on_voice(int from, const uint8_t *p, uint16_t len);
void voice_tick(void);
void voice_stop_all(void);

/* llm.c */
void llm_heard(int from, const char *text);
bool llm_in_charge(void);
void llm_start(void);

/* resync.c */
void resync_keep(int32_t tick);
void on_world_req(const uint8_t *p, uint16_t len);
void on_resync(const uint8_t *p, uint16_t len);
void resync_apply(void);

/* tick_thread.c: a player's display name for log lines (caller holds G.mx) */
const char *pn(int k);

#endif
