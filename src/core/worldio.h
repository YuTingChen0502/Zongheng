/* worldio.h - the whole World as bytes, for the 5.8 resync (P1): a player whose world went wrong
 * takes a correct one from someone else. Fixed field order, big-endian, so it does not depend on
 * how a compiler lays out the struct. */
#ifndef ZH_WORLDIO_H
#define ZH_WORLDIO_H

#include <stddef.h>
#include <stdint.h>

#include "engine.h"

#define WORLD_PACKED_MAX 16384

/* Bytes written, or -1 if cap is too small. */
int world_pack(const World *w, uint8_t *out, size_t cap);
/* 0, or -1 on malformed input (wrong length, out-of-range values). */
int world_unpack(const uint8_t *in, size_t len, World *w);

#endif
