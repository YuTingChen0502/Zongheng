/* sha256.h - SHA-256 for march destination commitments (R3.5, design doc 5.5). */
#ifndef ZH_SHA256_H
#define ZH_SHA256_H

#include <stddef.h>
#include <stdint.h>

void sha256(const void *data, size_t len, uint8_t out[32]);

#endif
