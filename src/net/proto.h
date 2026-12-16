/* proto.h - message types (design doc 5.9) and tick command encoding (5.3)
 *
 * Type ranges: 0x01-0x1F player->server, 0x20-0x3F server->player,
 * 0x40-0x4F player<->player. MSG_HEARTBEAT is used in both directions.
 * All multi-byte fields are network byte order (big-endian).
 */
#ifndef ZH_PROTO_H
#define ZH_PROTO_H

#include <stddef.h>
#include <stdint.h>

#include "map.h" /* MAX_P */

enum MsgType {
    /* player -> server */
    MSG_JOIN = 0x01,          /* join: player name */
    MSG_MESH_DONE = 0x02,     /* mesh complete */
    MSG_HEARTBEAT = 0x03,     /* heartbeat (both directions) */
    MSG_STALL_REPORT = 0x04,  /* stall report: peer, stuck tick */
    MSG_CMD_INVENTORY = 0x05, /* command inventory: peer, commands held */
    MSG_FINGERPRINT = 0x06,   /* world fingerprint: tick, hash */
    MSG_CARD_USE = 0x07,      /* card use: kind, target */
    MSG_FILE_TAKEN = 0x08,    /* file taken: tick, object id */
    MSG_DEST_DELIVER = 0x09,  /* destination handover: depart id, dest, nonce */
    MSG_LINE_COPY = 0x0A,     /* secret line copy */
    MSG_RESULT = 0x0B,        /* result: final scores */
    MSG_CMD_COPY = 0x0C,      /* command copy: same payload as MSG_TICK_CMDS */
    MSG_REJOIN_READY = 0x0D,  /* rejoin: caught up with the command log (empty) */
    MSG_MESH_STATUS = 0x0E,   /* mesh progress: epoch u8 | bitmask u8 of peers we are linked with (5.6) */
    MSG_WORLD_DUMP = 0x0F,    /* resync (5.8, P1): tick u32 | the world at that tick (worldio.h) */
    MSG_SPECTATE = 0x10,      /* spectator (5.12, P1): protocol version u16; sends nothing else but heartbeats */
    MSG_PICK_NATION = 0x11,   /* lobby: the capital (HQ digit u8 of the map, 0 = any) this player wants to start from */

    /* server -> player */
    MSG_GAME_SETUP = 0x20,    /* game setup: id, map, params, seed, address table */
    MSG_START = 0x21,         /* start: countdown */
    MSG_CMD_QUERY = 0x22,     /* command query: peer */
    MSG_OFFLINE = 0x23,       /* offline: peer, from tick, missing commands */
    MSG_CARD_KIND = 0x24,     /* card kind */
    MSG_WATCH_NOTICE = 0x25,  /* watch notice: regions, until (watcher hidden) */
    MSG_WATCH_RESULT = 0x26,  /* watch result: depart id, dest */
    MSG_TAP_BEGIN = 0x27,     /* tap begin: peers, until */
    MSG_TAP_END = 0x28,       /* tap end */
    MSG_TAP_CONTENT = 0x29,   /* tap content */
    MSG_NOISE = 0x2A,         /* line noise */
    MSG_DESYNC = 0x2B,        /* desync: tick, mismatching players */
    MSG_END = 0x2C,           /* end: final ranking */
    MSG_CMD_LOG = 0x2D,       /* command-log records, whole records only (see proto_log_chunk) */
    MSG_REJOIN = 0x2E,        /* rejoin welcome (from_tick 0) or announcement (RejoinMsg) */
    MSG_WORLD_REQ = 0x31,     /* resync: send us your world at this tick (tick u32) */
    MSG_RESYNC = 0x32,        /* resync: tick u32 | a correct world at that tick; take it and recompute */
    MSG_LOBBY = 0x33,         /* lobby roster before the match: seats, preset, length, who has joined (LobbyMsg) */
    MSG_RELAY = 0x30,         /* backup relay (5.7): player u8 | that player's tick-command payload */
    MSG_REFUSED = 0x2F,       /* why the server turns us away (UTF-8 text); the connection closes next */

    /* player <-> player */
    MSG_HELLO = 0x40,         /* hello: player id u8 | mesh epoch u8 (SetupMsg.epoch) */
    MSG_TICK_CMDS = 0x41,     /* tick commands: tick, command list */
    MSG_LINE = 0x42,          /* secret line: text or quick phrase */
    MSG_PING = 0x43,          /* latency probe: sender's clock u32 (ms); echoed back as MSG_PONG */
    MSG_PONG = 0x44,          /* the MSG_PING payload, unchanged */
    MSG_VOICE = 0x45,         /* voice line (R6.4, P1, experimental): seq u16 | 8 kHz 8-bit mu-law audio */
};

/* the in-tick commands (5.3) */
enum CmdOp {
    CMD_DEPART = 0x01, /* depart */
    CMD_REVEAL = 0x02, /* reveal */
    CMD_JOIN = 0x03,   /* join alliance */
    CMD_ALLOW = 0x04,  /* allow list */
    CMD_DEFECT = 0x05, /* defect */
    CMD_LINE = 0x07,   /* open/close secret line */
    CMD_CARD = 0x08,   /* use card (kind not included) */
};

#define COMMIT_LEN 32 /* SHA-256(dest || nonce || depart id) */
#define NONCE_LEN 16
#define MAX_CMDS 16   /* max commands per player per tick */

typedef struct {
    uint8_t op;
    union {
        struct { uint8_t from; uint16_t count; uint16_t depart_id; uint8_t commit[COMMIT_LEN]; } depart;
        struct { uint16_t depart_id; uint8_t dest; uint8_t nonce[NONCE_LEN]; } reveal;
        struct { uint8_t leader; uint8_t region; } join;
        struct { uint8_t add; uint8_t player; } allow;
        struct { uint8_t open; uint8_t peer; } line;
    } u;
} Cmd;

/* Tick command payload: tick u32 | n u8 | n x (op u8 + fields). An empty tick is n = 0.
 * Returns bytes written; -1 if cap is too small or a command is invalid. */
int proto_encode_tick(uint8_t *out, size_t cap, uint32_t tick, const Cmd *cmds, uint8_t n);

/* Decode at most max commands. Returns -1 on malformed input, unknown op or
 * trailing bytes. All peer input goes through here; bad data must never crash us. */
int proto_decode_tick(const uint8_t *in, size_t len, uint32_t *tick, Cmd *cmds, uint8_t *n, uint8_t max);

/* ---- control messages (player <-> server, peer hello) ---- */

#define PROTO_VERSION 16 /* bump on any wire-format change; the server refuses mismatched clients */
#define NAME_LEN 16       /* max player name bytes, not counting the terminator */
#define MAP_TEXT_MAX 4096

enum ParamPreset { PRESET_SHORT = 0, PRESET_STANDARD = 1 };

typedef struct {
    uint16_t version;       /* PROTO_VERSION of the sender */
    char name[NAME_LEN + 1];
    uint16_t listen_port;   /* where this player accepts peer connections */
} JoinMsg;

typedef struct {
    uint8_t you;            /* your player id */
    uint8_t nplayers;
    uint8_t preset;         /* enum ParamPreset */
    uint32_t match_ticks;   /* 0 = preset default; tests use short matches */
    uint64_t seed;          /* shared seed (5.4) */
    uint8_t epoch;          /* mesh round: 0, then +1 every time a mesh timeout reseats someone (5.6) */
    uint32_t ip[MAX_P];     /* IPv4, host byte order */
    uint16_t port[MAX_P];
    char name[MAX_P][NAME_LEN + 1];
    uint16_t map_len;
    char map_text[MAP_TEXT_MAX + 1];
} SetupMsg;

/* MSG_LOBBY (server -> player, while waiting for players): seats u8 | preset u8 | match_ticks u32 |
 * map u8 | map_max u8 | n u8 | n x (name, pick u8) | nations u8 | nations x (digit u8, name). Sent to everyone in the lobby
 * whenever someone joins, leaves or picks a nation. Nations are the map's capitals (HQ digits) a
 * player may choose to start from; none on maps without them. */
#define NATION_LEN 15
#define LOBBY_MAP_FIXED 255
typedef struct {
    uint8_t seats;          /* players the match is for */
    uint8_t preset;         /* enum ParamPreset */
    uint32_t match_ticks;   /* 0 = preset default */
    uint8_t map;            /* room_maps[] id the host chose, LOBBY_MAP_FIXED = set on the command line */
    uint8_t map_max;        /* the most seats that map allows */
    uint8_t n;              /* joined so far */
    char name[MAX_P][NAME_LEN + 1];
    uint8_t pick[MAX_P];    /* HQ digit each has picked, 0 = any */
    uint8_t nnations;
    uint8_t nation_digit[MAX_P];
    char nation[MAX_P][NATION_LEN + 1];
} LobbyMsg;

int proto_encode_join(uint8_t *out, size_t cap, const JoinMsg *m);
int proto_decode_join(const uint8_t *in, size_t len, JoinMsg *m);
int proto_encode_lobby(uint8_t *out, size_t cap, const LobbyMsg *m);
int proto_decode_lobby(const uint8_t *in, size_t len, LobbyMsg *m);
int proto_encode_setup(uint8_t *out, size_t cap, const SetupMsg *m);
int proto_decode_setup(const uint8_t *in, size_t len, SetupMsg *m);

/* tick u32 + fingerprint u64: used by MSG_FINGERPRINT and MSG_RESULT */
int proto_encode_tick_fp(uint8_t *out, size_t cap, uint32_t tick, uint64_t fp);
int proto_decode_tick_fp(const uint8_t *in, size_t len, uint32_t *tick, uint64_t *fp);

/* ---- disconnect handling (5.7) ---- */

/* MSG_STALL_REPORT (player -> server): peer u8 | stuck tick u32 */
int proto_encode_stall(uint8_t *out, size_t cap, uint8_t peer, uint32_t tick);
int proto_decode_stall(const uint8_t *in, size_t len, uint8_t *peer, uint32_t *tick);

#define MAX_HELD 64 /* tick records in one inventory / offline message (>= the client's window) */

/* One player's commands for several ticks, as held by someone.
 * MSG_CMD_INVENTORY (player -> server): peer u8 | n u8 | n x (len u16 | tick-command payload)
 * MSG_OFFLINE (server -> player):       peer u8 | from_tick u32 | n u8 | same records
 * MSG_CMD_QUERY (server -> player) is just peer u8. */
typedef struct {
    uint8_t peer;            /* whose commands */
    uint32_t from_tick;      /* MSG_OFFLINE only: offline from this tick on (R7.4) */
    uint8_t n;
    struct {
        uint32_t tick;
        uint8_t ncmd;
        Cmd cmd[MAX_CMDS];
    } rec[MAX_HELD];
} CmdBatch;

int proto_encode_inventory(uint8_t *out, size_t cap, const CmdBatch *b);
int proto_decode_inventory(const uint8_t *in, size_t len, CmdBatch *b);
int proto_encode_offline(uint8_t *out, size_t cap, const CmdBatch *b);
int proto_decode_offline(const uint8_t *in, size_t len, CmdBatch *b);

/* ---- rejoin (P1) ----
 * MSG_REJOIN (server -> player): peer u8 | from_tick u32 | ip u32 | port u16 | now_tick u32.
 * from_tick == 0: the welcome, sent only to the returning player before its MSG_GAME_SETUP:
 *   catch up on the command log to now_tick, then send MSG_REJOIN_READY.
 * from_tick > 0: the announcement to everyone: peer is back from from_tick, reachable at ip:port. */
typedef struct {
    uint8_t peer;
    uint32_t from_tick;
    uint32_t ip;             /* IPv4, host byte order */
    uint16_t port;
    uint32_t now_tick;
} RejoinMsg;

int proto_encode_rejoin(uint8_t *out, size_t cap, const RejoinMsg *m);
int proto_decode_rejoin(const uint8_t *in, size_t len, RejoinMsg *m); /* -1 unless exactly 15 bytes */

/* Command-log records, the .zhlog file's format; MSG_CMD_LOG carries them back to back.
 * A record is tick u32 | player u8 | len u16 | tick-command payload, or a marker with len 0:
 * player = LOG_OFFLINE | p (p offline from tick, 5.7) or LOG_ONLINE | p (p back from tick). */
#define LOG_REC_HDR 7
#define LOG_OFFLINE 0x80
#define LOG_ONLINE 0x40

int proto_encode_log_rec(uint8_t *out, size_t cap, uint32_t tick, uint8_t player, const uint8_t *payload,
                         uint16_t len);
/* Bytes consumed, or -1 if `in` holds less than one whole record. */
int proto_decode_log_rec(const uint8_t *in, size_t len, uint32_t *tick, uint8_t *player, const uint8_t **payload,
                         uint16_t *plen);
/* End offset of the longest run of whole records starting at `off` that fits in `cap` bytes;
 * `off` itself when the next record is truncated or larger than `cap`. */
size_t proto_log_chunk(const uint8_t *recs, size_t len, size_t off, size_t cap);

/* ---- secret line text (MSG_LINE, peer to peer only; R6.4) ---- */
#define LINE_TEXT_MAX 160 /* bytes of UTF-8 */
int proto_encode_line(uint8_t *out, size_t cap, const char *text);
int proto_decode_line(const uint8_t *in, size_t len, char *text, size_t cap); /* cap > LINE_TEXT_MAX */

/* ---- intel cards (R6.6, 5.5): server-relayed, never part of the World ----
 * One struct for all of them; each message type uses only some fields:
 *   MSG_FILE_TAKEN   (p->s) tick, a = region            we picked up a file at that tick
 *   MSG_CARD_KIND    (s->p) kind                         the kind of the card we just got
 *   MSG_CARD_USE     (p->s) kind, tick, a, b             watch: a = region; tap: players a and b
 *   MSG_WATCH_NOTICE (s->p) tick (from), until, regions, role  role 0: marches leaving these regions get
 *                                                        delivered; role 1: this is your own watch (a rejoin)
 *   MSG_DEST_DELIVER (p->s) id, dest, nonce              one of our marches in a watched window
 *   MSG_WATCH_RESULT (s->p) a = player, b = from, count, id, dest
 *   MSG_TAP_BEGIN    (s->p) a, b, until, role            role 0: copy your lines with the other to the
 *                                                        server; role 1: you are the listener
 *   MSG_NOISE        (s->p) a = the other end of the tapped line  ("線路有雜音")
 * MSG_LINE_COPY (p->s: a = to) and MSG_TAP_CONTENT (s->p: a = from, b = to) carry line text. */
enum CardKind { CARD_NONE = 0, CARD_WATCH = 1, CARD_TAP = 2 }; /* 監視 / 監聽 */

typedef struct {
    uint8_t kind;
    uint8_t a, b;
    uint8_t role;
    uint8_t dest;
    uint16_t id;
    uint16_t count;
    uint32_t tick, until;
    uint64_t regions;        /* bit r = region r (MAX_R <= 64) */
    uint8_t nonce[NONCE_LEN];
} IntelMsg;

int proto_encode_intel(uint8_t *out, size_t cap, uint8_t type, const IntelMsg *m);
int proto_decode_intel(const uint8_t *in, size_t len, uint8_t type, IntelMsg *m);
int proto_encode_tap_text(uint8_t *out, size_t cap, uint8_t a, uint8_t b, const char *text);
int proto_decode_tap_text(const uint8_t *in, size_t len, uint8_t *a, uint8_t *b, char *text, size_t cap);

#endif
