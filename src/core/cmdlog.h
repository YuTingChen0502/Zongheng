/* cmdlog.h - a match's command history: every player's commands for every tick, plus
 * "offline from tick t" (5.7) and "back from tick t" (rejoin) marks.
 *
 * Filled from the server's command log (tools/replay.c reads the .zhlog file; a returning
 * player gets the same records in MSG_CMD_LOG), it gives the exact TickInput a live client
 * fed to engine_step() for each tick. Not engine code: it allocates.
 */
#ifndef ZH_CMDLOG_H
#define ZH_CMDLOG_H

#include <stdbool.h>
#include <stdint.h>

#include "engine.h"

typedef struct CmdLog CmdLog;

CmdLog *cmdlog_new(int nplayers, int32_t ticks, int cmd_delay); /* NULL when out of memory */
void cmdlog_free(CmdLog *c);

/* 0 stored (an exact duplicate is ignored: the sender is the same), 1 out of range, -1 out of memory. */
int cmdlog_set_cmds(CmdLog *c, int32_t t, int player, const Cmd *cmds, int n);
void cmdlog_set_offline(CmdLog *c, int player, int32_t t);
void cmdlog_set_online(CmdLog *c, int player, int32_t t);

/* One record in log format (proto.h): a marker or a tick-command payload.
 * 0 used, 1 dropped (garbage, unknown player, tick mismatch or past the end), -1 out of memory. */
int cmdlog_add_record(CmdLog *c, uint32_t tick, uint8_t player, const uint8_t *payload, uint16_t len);

/* Tick t's input given the world `w` at the start of t, built the way the live client builds it:
 * player p counts iff (w->offline[p] ? back at t : not offline at t), from cmd_delay on; offline
 * and online marks on the same tick cancel out. Returns the lowest counted player whose record
 * is missing (its ncmd left 0), or -1 when the input is complete. */
int cmdlog_input(const CmdLog *c, const World *w, int32_t t, TickInput *in);

bool cmdlog_was_offline(const CmdLog *c, int player);                  /* any offline mark */
bool cmdlog_mark(const CmdLog *c, int player, int32_t t, bool online); /* is that mark at tick t? */

/* Look ahead in the log for the destination revealed when `mv` arrives (R3.5), verified
 * against `mv->commit`, its reach (R3.2) and offline marks up to arrival. Returns the region
 * index, or -1 if the arrival tick is not recorded or has no valid CMD_REVEAL. */
int cmdlog_reveal_dest(const CmdLog *c, const World *w, const Map *m, const March *mv);

#endif
