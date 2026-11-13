/* engine.h - the rules engine (rulebook R1-R7)
 *
 * This is the contract between the network code and the rules. Given the
 * world at tick t and every player's commands for tick t, engine_step()
 * computes tick t+1. It is shared by every program that needs the rules:
 *   - player clients in lockstep (5.2)
 *   - the server, if the professor picks server-authoritative (5.15)
 *   - bots, the replay tool, and unit tests
 *
 * Determinism rules (break one and clients silently diverge):
 *   - integers only; scores are in 0.01-point units (CENTI)
 *   - no time(), no rand(); randomness only via World.rng (shared seed)
 *   - no malloc; World is fixed-size so it can be memcpy'd and compared
 *   - ties are broken by player id, lowest first (R7.3)
 */
#ifndef ZH_ENGINE_H
#define ZH_ENGINE_H

#include <stdbool.h>
#include <stdint.h>

#include "map.h"
#include "params.h"
#include "proto.h"
#include "rng.h"

#define MAX_MARCH 128
#define MAX_OBJECTS 8
#define MAX_EVENTS 64
#define NO_PLAYER (-1)

enum ObjectKind { OBJ_NONE = 0, OBJ_RECRUIT = 1, OBJ_FILE = 2 }; /* 人手 / 檔案 */

typedef struct {
    int8_t owner;            /* territory owner, NO_PLAYER if none (R2.1) */
    uint16_t units[MAX_P];   /* each player's stack here (R3.1) */
    uint8_t object;          /* enum ObjectKind */
    int8_t timer_side;       /* side whose timer is running, NO_PLAYER if none (R2.8) */
    int32_t timer_ticks;
    int32_t standoff_since;  /* tick the standoff began, -1 if none (R5.6) */
} Region;

/* Sides (一方) are players until alliances land (R4); then a side is an alliance or a lone player. */

typedef struct {
    bool used;
    uint8_t region;
    uint8_t leader;
    uint8_t members[MAX_P];  /* in join order, leader not included (R4.5) */
    uint8_t nmembers;
    uint32_t allow;          /* allow-list bitmask by player id (R4.1) */
} Alliance;

typedef struct {
    bool used;
    uint16_t depart_id;
    uint8_t player;
    uint8_t from;
    uint16_t count;
    int32_t arrive_tick;
    int8_t dest;             /* -1 until revealed (R3.5) */
    uint8_t commit[COMMIT_LEN];
    bool defected;           /* defected while marching (R4.7) */
} March;

typedef struct {
    int32_t tick;
    Region region[MAX_R];
    Alliance alliance[MAX_P];
    March march[MAX_MARCH];
    int64_t score[MAX_P];    /* CENTI units */
    uint8_t hand_count[MAX_P]; /* public; card kinds live only in the owner's client */
    bool offline[MAX_P];
    int32_t next_object_tick;
    Rng rng;
} World;

/* One tick's input: every player's commands, already decoded and in order. */
typedef struct {
    Cmd cmd[MAX_P][MAX_CMDS];
    uint8_t ncmd[MAX_P];
    bool went_offline[MAX_P]; /* offline from this tick on (R7.4) */
} TickInput;

enum EventType {
    EV_NONE = 0,
    EV_ARRIVE, EV_FIGHT, EV_STANDOFF, EV_DEFECT, EV_CAPTURE,
    EV_OBJECT_SPAWN, EV_OBJECT_TAKEN, EV_REFILL, EV_ENDGAME, EV_REVEAL_FAIL,
    EV_INVALID_CMD,          /* a = player, value = op; the command was ignored */
    EV_ALERT,                /* a = territory owner: someone started timing your territory (R6.3; who is hidden) */
    EV_DEPART,               /* a = player, value = units; destination stays secret (R3.5) */
};

typedef struct {
    uint8_t type;            /* enum EventType */
    int8_t region;
    int8_t a, b;             /* players involved, NO_PLAYER if n/a */
    int32_t value;
} Event;

/* What happened this tick, so the UI can highlight it (doc: 高光時刻). */
typedef struct {
    Event ev[MAX_EVENTS];
    int n;
} Events;

/* Fog of war (R6.1/R6.2). The UI must read the world only through this. */
typedef struct {
    const World *world;
    int player;
    bool visible[MAX_R];
    bool spotlit[MAX_P];     /* 被盯上: score leaders (all tied), whose units are public */
} View;

void engine_init(World *w, const Map *m, const Params *p, uint64_t seed);
void engine_step(World *w, const Map *m, const Params *p, const TickInput *in, Events *out);
uint64_t world_fingerprint(const World *w); /* public state only (5.8) */

/* Can this command apply to this world? engine_step calls it on every command first
 * and drops the ones that fail (logged as EV_INVALID_CMD), identically on every client.
 * It only rejects impossible input (bad ids, more units than you have, unknown march);
 * rule outcomes such as a refused join or a failed reveal stay with the rules. */
bool engine_cmd_valid(const World *w, const Map *m, const Params *p, int player, const Cmd *c);
void make_view(const World *w, const Map *m, int player, View *out);

/* SHA-256(dest || nonce || depart_id) for CMD_DEPART; the reveal must reproduce it (R3.5). */
void engine_commit(uint8_t dest, const uint8_t nonce[NONCE_LEN], uint16_t depart_id, uint8_t out[COMMIT_LEN]);

/* 總人數 (glossary): units in regions plus units marching. */
int engine_total_units(const World *w, int player);

#endif
