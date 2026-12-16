/* playback.h - run a recorded match through the engine again (design doc 5.12)
 *
 * A Playback holds the inputs of a whole match: seed, map, parameters, every player's
 * commands for every tick, and offline markers. Feeding them to engine_step() again
 * reproduces the match tick for tick. Two programs fill one:
 *   - tools/replay.c from the server's command log (.zhlog)
 *   - client/client.c from the TickInputs it ran, so a player can watch the match they
 *     just played without the server's log
 * The interactive half (speed, pause, seeking, fog, the log panel) drives a UiSnapshot,
 * so any interface that implements ui.h can show it.
 *
 * Also here: the event ring and match statistics that both the client and playback put
 * into UiSnapshot (ui.h), so every program fills them the same way.
 */
#ifndef ZH_PLAYBACK_H
#define ZH_PLAYBACK_H

#include <stdbool.h>
#include <stdint.h>

#include "engine.h"
#include "ui.h"

typedef struct Playback Playback;

/* A playback for `nplayers` players over p->match_ticks ticks; NULL when out of memory. */
Playback *pb_new(const Map *m, const Params *p, uint64_t seed, int nplayers);
void pb_free(Playback *pb);
void pb_set_name(Playback *pb, int k, const char *name);
/* What the interface calls player k: the server's computer players "bot<N>" get a famous name, of
 * the era of a historical map m (by the capital they start from) or else a strategist's (display
 * only; the protocol, logs and tests still see "bot<N>"). m may be NULL. */
void ui_display_name(char *dst, size_t n, const char *raw, const Map *m, int k);

/* Player `player`'s commands for tick t. The first record of a tick wins (duplicates carry the same
 * content). Returns 0, 1 if it was ignored (out of range or duplicate), -1 when out of memory. */
int pb_set_cmds(Playback *pb, int32_t t, int player, const Cmd *cmds, int n);
/* Player offline from tick t on (R7.4) / back from tick t on (rejoin). Stored in a CmdLog (common/cmdlog.h),
 * so playback builds each TickInput exactly the way a live client does. */
void pb_set_offline(Playback *pb, int player, int32_t t);
void pb_set_online(Playback *pb, int player, int32_t t);
/* One .zhlog record (proto.h): a marker or a tick-command payload. 0 used, 1 dropped, -1 out of memory. */
int pb_add_record(Playback *pb, uint32_t tick, uint8_t player, const uint8_t *payload, uint16_t len);
/* Keep the exact input a client fed to engine_step() for tick t. Returns 0 or -1 when out of memory. */
int pb_record(Playback *pb, int32_t t, const TickInput *in);

/* Live (zh-replay --watch): records keep arriving. Play runs only as far as every input is in,
 * and the status bar says so. */
void pb_set_live(Playback *pb, bool live);

/* Headless use */
void pb_restart(Playback *pb);
void pb_step(Playback *pb, Events *ev);
const World *pb_world(const Playback *pb);
const Map *pb_map(const Playback *pb);
int32_t pb_ticks(const Playback *pb);
bool pb_over(const Playback *pb);
int pb_players(const Playback *pb);
bool pb_mark(const Playback *pb, int player, int32_t t, bool online); /* offline/online mark at tick t? */
bool pb_was_offline(const Playback *pb, int player);                  /* any offline mark */
/* The first tick a live client would have waited forever on, if any. */
bool pb_gap(const Playback *pb, int32_t *tick, int *player);

/* Interactive use: the interface calls pb_snapshot() every frame and the playback advances
 * by wall time inside it. */
void pb_say(Playback *pb, int tone, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
bool pb_key(Playback *pb, int ch);     /* the playback keys: space + - , . [ ] v Tab */
void pb_seek(Playback *pb, int32_t to); /* jump on the next snapshot */
void pb_snapshot(Playback *pb, UiSnapshot *s);

/* ---- shared by the client and playback ---- */

void ui_ring_push(UiEvent *ring, uint32_t *seq, const Events *ev, int32_t tick);
void ui_stats_reset(UiStats *st);
/* Count this tick's events and sample scores; `w` is the world after the tick. */
void ui_stats_feed(UiStats *st, const World *w, const Events *ev, int nplayers);

#endif
