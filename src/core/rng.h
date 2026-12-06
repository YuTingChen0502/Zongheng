/* rng.h - shared-seed PRNG (design doc 5.4)
 *
 * Every client must draw the exact same numbers in the same order, so the
 * algorithm is fixed (splitmix64) and never rand()/random(). */
#ifndef ZH_RNG_H
#define ZH_RNG_H

#include <stdint.h>

typedef struct { uint64_t s; } Rng;

void rng_seed(Rng *r, uint64_t seed);
uint64_t rng_next(Rng *r);
/* Uniform-ish integer in [0, n). n must be > 0. Modulo bias is fine: it is
 * deterministic, which is all that matters here. */
uint32_t rng_below(Rng *r, uint32_t n);

#endif
