/* server.h - shared by the server's source files (design doc 5.6-5.11)
 *
 * One match state (Server S) changed only by the connection thread; the timer
 * and log threads talk to it through a pipe and a queue. See main.c for the overview.
 */
#ifndef ZH_SERVER_H
#define ZH_SERVER_H

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "buf.h"
#include "engine.h" /* engine_commit only: the server never steps the game */
#include "frame.h"
#include "net.h"
#include "params.h"
#include "proto.h"

#define MAX_CONN 16
#define HEARTBEAT_TIMEOUT_MS 3000 /* 〔斷線判定〕 */
#define COUNTDOWN_MS 3000         /* 〔開局倒數〕; --intro SEC adds SEC for the graphical intro */
#define INTRO_MAX_SEC 57          /* MSG_START carries the countdown in 16 bits: stay under 60 s */
#define FP_WINDOW 16
#define TIMER_MS 100 /* timer thread period */
#define REJOIN_MARGIN SEC(3)    /* rejoin tick = newest logged tick + 1 + this: time for the announcement */
#define REJOIN_MIN_LEFT SEC(10) /* no rejoin this close to the end */
#define MESH_TIMEOUT_MS 10000   /* 〔互連逾時〕: everyone must be meshed this long after the setup (5.6 step 7) */
#define RESEAT_TIMEOUT_MS 10000 /* bots spawned for a reseat must join within this */
#define MAX_RESEATS 3           /* mesh rounds before we give up on the match */

typedef enum { S_WAIT_PLAYERS, S_MESHING, S_RUNNING, S_ENDED } ServerState;
extern const char *const state_name[];

/* per-seat sub-state while RUNNING (5.10) */
typedef enum { P_ONLINE, P_SUSPECT, P_DROPPING, P_OFFLINE, P_REJOINING } PlayerState;
extern const char *const pstate_name[];

#define RING 64 /* command copies kept in memory per player, for the 5.7 merge */

typedef struct {
    int fd;                 /* -1 = free slot */
    FrameReader *rd;
    bool joined;
    int player;             /* player id once the game is set up, else -1 */
    char name[NAME_LEN + 1];
    uint32_t ip;
    uint16_t port;
    bool mesh_done;
    bool offline;
    int64_t last_heard;
    bool reported;
    uint32_t result_tick;
    uint64_t result_fp;
    bool spectator;         /* MSG_SPECTATE: watches only, never a player (5.12) */
    uint8_t pick;           /* MSG_PICK_NATION: HQ digit wanted, 0 = any */
} Conn;

/* A depart as seen in a player's command copy: enough to check a later destination delivery (5.5). */
typedef struct {
    bool used;
    uint16_t id;
    uint8_t from;
    uint16_t count;
    uint32_t tick;
    uint8_t commit[COMMIT_LEN];
} DepartCopy;

/* One player's tick commands keyed by tick % RING; used for our copies and for the merge. */
typedef struct {
    bool have[RING];
    uint32_t tick[RING];
    uint8_t ncmd[RING];
    Cmd cmd[RING][MAX_CMDS];
} CmdRing;

typedef struct {
    ServerState state;
    int listen_fd;
    uint16_t port;
    Conn conn[MAX_CONN];
    int nplayers;           /* seats in this match */
    int by_player[MAX_P];   /* player id -> conn index */
    SetupMsg setup;
    const char *map_path;
    const char *log_path;
    const char *client_path;
    uint8_t preset;
    uint32_t match_ticks;
    bool autostart;
    int countdown_ms;        /* sent in MSG_START: COUNTDOWN_MS, plus --intro */
    int room_map;            /* --room: room_maps[] id, set from the lobby (stdin `map`, `seats`); -1 = fixed by -n/-m */
    bool start_asked;        /* the host typed start: begin as soon as every seat is filled */
    int nnations;            /* the map's capitals players may pick (nations_scan), -1 = not scanned yet */
    uint8_t nation_digit[MAX_P];
    char nation[MAX_P][NATION_LEN + 1];
    bool lobby_dirty;        /* someone joined or left the lobby: send MSG_LOBBY (lobby_send) */
    int bots_spawned;
    /* mesh timeout (5.6 step 7) */
    int64_t mesh_deadline;  /* MESHING: reseat whoever is not linked up by then */
    bool reseating;         /* seats were emptied; waiting for the bots that fill them to join */
    int reseats;            /* reseat rounds so far */
    uint8_t mesh_links[MAX_P]; /* MSG_MESH_STATUS: bit q = linked with player q, this epoch */
    int test_no_mesh_bot;   /* test hook: bot number that never links with its peers, 0 = none */
    /* reconciliation (5.8) */
    uint32_t fp_tick[FP_WINDOW];
    uint64_t fp[FP_WINDOW][MAX_P];
    bool fp_have[FP_WINDOW][MAX_P];
    /* disconnect handling (5.7) */
    Params params;
    PlayerState pstate[MAX_P];
    CmdRing copies[MAX_P];  /* our own command copies, per player */
    int64_t copy_hi[MAX_P]; /* highest tick copied to us, -1 if none */
    uint32_t drop_queue;    /* bitmask of players waiting for their drop to start */
    int dropping;           /* player whose drop is in progress, -1 if none */
    uint32_t awaiting;      /* bitmask of players we still need an inventory from */
    CmdRing merged;         /* the dropping player's commands, merged from everyone */
    int test_drop_bot;      /* test hook: bot number that drops at test_drop_tick, 0 = none */
    uint32_t test_drop_tick;
    int exit_code;
    bool quit;
    /* intel cards (R6.6, 5.5): the server deals card kinds and relays watch and tap results */
    Map map;
    Rng card_rng;           /* the server's own dice; never the shared World seed (5.4) */
    uint8_t hand[MAX_P][8]; /* kinds dealt and not yet used */
    int nhand[MAX_P];
    struct { uint32_t tick; uint8_t region; } claimed[MAX_P][8]; /* recent file claims, to drop repeats */
    int nclaimed[MAX_P];
    DepartCopy departs[MAX_P][256]; /* from command copies, keyed by depart id, to check deliveries */
    struct { bool used; uint8_t watcher; uint64_t regions; uint32_t from, until; } watch[16];
    struct { bool used; uint8_t listener, a, b; uint32_t until; } tap[16];
    /* rejoin (P1): every log record also lives here, to bring a returning player up to date */
    uint8_t *hist;
    size_t hist_len, hist_cap;
    bool hist_broken;       /* out of memory once: the history is incomplete, so no more rejoins */
    int64_t hist_hi;        /* newest tick in the log, -1 if none */
    uint32_t fwd_below[MAX_P]; /* forward new records with a tick below this to that player (catch-up) */
    uint32_t rejoin_from[MAX_P]; /* tick the player last came back on, 0 if never */
    /* backup relay (5.7, P1): relay[a] bit x = a lost its link to x while x is alive; forward x's copies to a */
    uint32_t relay[MAX_P];
    /* resync (5.8, P1): after a desync the minority gets a correct world from the majority */
    struct { bool active; uint32_t tick; uint64_t fp; uint32_t minority; int donor; } resync;
    int test_cut_bot;       /* test hook: bot number that cuts one peer link at test_cut_tick, 0 = none */
    uint32_t test_cut_tick;
    int test_corrupt_bot;   /* test hook: bot number whose world goes wrong at test_corrupt_tick, 0 = none */
    uint32_t test_corrupt_tick;
    int llm_bots;           /* the first this many bots run with --llm (P2) */
    bool test_voice_bots;   /* test hook: every bot passes --test-voice */
} Server;

extern Server S; /* the match state: only the connection thread (main.c) changes it */


/* log_writer.c */
int log_open(const char *path, const SetupMsg *s);
void log_push(uint32_t tick, int player, const uint8_t *data, uint16_t len);
void log_close(void);

/* drop.c */
bool ring_put(CmdRing *r, uint32_t tick, const Cmd *cmds, uint8_t n);
void finish_drop(void);
void request_drop(int p, const char *why);
void on_inventory(Conn *c, const uint8_t *p, uint16_t len);
void relay_start(int a, int x, uint32_t from_tick);
void relay_copy(int x, const uint8_t *payload, uint16_t len);

/* lobby.c */
void fill_with_bots(void);
void begin_game(void);
void lobby_send(void);
void on_pick_nation(int i, const uint8_t *p, uint16_t len);
void maybe_start(void);
void send_setup(int p);
uint32_t addr_for(int to, uint32_t ip);
void mesh_timeout(const char *why);
bool reseat_join(int i);
void refuse(int i, const char *why);
void check_fingerprints(uint32_t tick);
void maybe_end(void);
void on_world_dump(int k, const uint8_t *p, uint16_t len);
bool replay_log(int32_t tick, World *w);

/* spectate.c */
void to_spectators(uint8_t type, const void *p, uint16_t len);
void spectators_setup(void);
void on_spectate(int i, const uint8_t *p, uint16_t len);

/* intel.c */
uint32_t server_tick(void); /* roughly the tick the match is at */
void send_intel(int k, uint8_t type, const IntelMsg *m);
void remember_departs(int k, uint32_t tick, const Cmd *cmds, uint8_t n);
void on_intel(int k, uint8_t type, const uint8_t *p, uint16_t len);

/* rejoin.c */
void rejoin(int i, const JoinMsg *j);
void rejoin_ready(int i);

/* timer.c */
void check_timers(void);
int timer_start(void);
void timer_stop(void);
int timer_fd(void);  /* read end of the timer pipe, for the select() loop */
void on_timer(void); /* the timer pipe is readable: run check_timers() */

/* main.c */
void set_state(ServerState st);
void anomaly(const Conn *c, uint8_t type);
bool counted(int p);
int joined_count(void);
int room_max(void);
void room_resolve_map(void);
void conn_close(int i, const char *why);
void send_to(int i, uint8_t type, const void *p, uint16_t len);
void broadcast(uint8_t type, const void *p, uint16_t len);
void record(uint32_t tick, int player, const uint8_t *data, uint16_t len);

#endif
