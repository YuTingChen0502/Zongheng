/* engine.h - the rules engine (rulebook R1-R7)
 *
 * This is the contract between the network code and the rules. Given the
 * world at tick t and every player's commands for tick t, engine_step()
 * computes tick t+1. It is shared by every program that needs the rules:
 *   - player clients in lockstep (5.2)
 *   - the server, when it replays its command log to arbitrate a desync (5.8)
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
#define MAX_EVENTS 64
#define NO_PLAYER (-1)

typedef struct {
    int8_t owner;            /* territory owner, NO_PLAYER if neutral (R2.1) */
    uint16_t units[MAX_P];   /* each player's stack here (R3.1) */
    uint16_t neutral_units;  /* neutral garrison units (R2.1) */
} Region;

/* A side (一方) in a region is an alliance or a player not in one. Sides are named by their
 * leader's player id: engine_side_of() gives the side a player's units in a region belong to. */
#define MARCHING 255         /* Alliance.region while the whole alliance is on the move (R4.4) */

typedef struct {
    bool used;
    uint8_t region;          /* MARCHING while it moves with its leader's march */
    uint8_t leader;          /* 帶頭者 */
    uint8_t members[MAX_P];  /* 協力者 in join order, leader not included (R4.5) */
    uint8_t nmembers;
    int16_t march;           /* the leader's march slot while MARCHING, else -1 */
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
    int16_t follow;          /* slot of the leader march this one moves with (R4.4), -1 if own */
} March;

typedef struct {
    int32_t tick;
    Region region[MAX_R];
    Alliance alliance[MAX_P];
    March march[MAX_MARCH];
    int64_t score[MAX_P];    /* CENTI units */
    uint8_t hand_count[MAX_P]; /* public; card kinds live only in the owner's client */
    bool offline[MAX_P];
    bool eliminated[MAX_P];  /* true once player has 0 castles and 0 units */
    int32_t exposed_until[MAX_P]; /* R4.7: spotlighted on all clients until this tick */
    uint32_t allow[MAX_P];   /* each leader's allow list, bit k = player k may join (R4.1) */
    int8_t line[MAX_P];      /* who each player is on a secret line with, -1 if free (R6.4) */
    struct {
        int8_t leader;       /* join this side when one of our marches arrives at region (R4.2) */
        uint8_t region;
    } intent[MAX_P];
    int32_t ask_until[MAX_P]; /* R4.8: intent[k] is an open request to its leader until this tick (0 = none) */
    Rng rng;
} World;

/* One tick's input: every player's commands, already decoded and in order. */
typedef struct {
    Cmd cmd[MAX_P][MAX_CMDS];
    uint8_t ncmd[MAX_P];
    bool went_offline[MAX_P]; /* offline from this tick on (R7.4) */
    bool went_online[MAX_P];  /* back from this tick on (rejoin); with went_offline on the same tick, no change */
} TickInput;

enum EventType {
    EV_NONE = 0,
    EV_ARRIVE, EV_FIGHT, EV_DEFECT, EV_CAPTURE,
    EV_REFILL, EV_ENDGAME, EV_REVEAL_FAIL,
    EV_INVALID_CMD,          /* a = player, value = op; the command was ignored */
    EV_DEPART,               /* a = player, value = units; destination stays secret (R3.5) */
    EV_JOIN,                 /* a = player, b = leader, value 1 joined / 0 refused (R4.2) */
    EV_LEADER,               /* a = new leader of the alliance in region (R4.5) */
    EV_LINE_OPEN,            /* a, b now on a secret line (R6.4; who talks to whom is public) */
    EV_LINE_BUSY,            /* a called b, b (or a) was busy */
    EV_LINE_CLOSE,           /* a hung up on b */
    EV_CARD_USED,            /* a used an intel card (R6.2: public, kind hidden) */
    EV_ELIMINATED,           /* a = player eliminated (0 castles, 0 units) */
    EV_HQ_BLOCKED,           /* a = player turned back from b's protected HQ in region, value = units (R2.10) */
    EV_ASK,                  /* a asks leader b to let them join in region (R4.8); value 1 = new, 0 = lapsed */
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
bool engine_match_over(const World *w, const Params *p);
/* R2.10: the HQ's original owner while region r is a protected HQ (early in the match, still
 * held by that owner), else NO_PLAYER. */
int engine_hq_protected(const World *w, const Map *m, const Params *p, int r);
/* What a castle's terrain (R2.11, R2.12) and specialty (R2.13) do; the rules and the computer player both read
 * these, so a 要塞 or 富庶 is never judged differently from how it fights or pays.
 * engine_garrison: the neutral garrison castle r starts with (0 for an HQ); engine_hold_pct: the effective
 * strength % its holder fights at (100 = no bonus; the HQ bonus of R5.6 is separate); engine_score_mult:
 * x territory points per second; engine_spawn_mult: spawn speed multiplier (before R2.9's last-castle boost);
 * engine_unit_cap: auto-spawn stops at this many of the owner's units. */
int engine_garrison(const Map *m, const Params *p, int r);
int engine_hold_pct(const Map *m, const Params *p, int r);
int engine_score_mult(const Map *m, const Params *p, int r);
int engine_spawn_mult(const Map *m, const Params *p, int r);
int engine_unit_cap(const Map *m, const Params *p, int r);
/* R4.8: is k's request to leader `to` open right now (not yet allowed)? */
bool engine_asking(const World *w, int k, int to);
/* R4.1: are a and b allies (everywhere on the map)? allow[] holds the camps, symmetric. */
bool engine_allied(const World *w, int a, int b);
uint64_t world_fingerprint(const World *w); /* public state only (5.8) */

/* Long-distance orders (遠征, played by the client as one adjacent march after another; the rules
 * still only move to a neighbour, R3.2). A route may pass only through `player`'s own castles.
 * engine_route: the castles after `from` on a shortest such route to `dest`, written to path (up to max),
 * returns how many (dest last), or 0 if there is none. engine_reach: bit r set = a route to r exists. */
int engine_route(const World *w, const Map *m, int player, int from, int dest, uint8_t *path, int max);
uint64_t engine_reach(const World *w, const Map *m, int player, int from);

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

/* The side player k's units in region r belong to: the alliance leader, or k itself. */
int engine_side_of(const World *w, int r, int k);
/* Index into World.alliance of the alliance standing in region r led by or including k, or -1. */
int engine_alliance_at(const World *w, int r, int k);

#endif
