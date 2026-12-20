/*
 * Canonical gameplay-state CRC for the pinned FPDoom/Linux Doom tree.
 *
 * The byte stream is private to format version 2.  Integer fields are emitted
 * explicitly in little-endian order and references are canonical indices/IDs;
 * no object representation, padding, or address is hashed.
 */

#ifndef D_BENCH_STATE_H
#define D_BENCH_STATE_H

#include <stdint.h>

#include "doomtype.h"

#define D_BENCHMARK_STATE_CRC_FORMAT 2u

/*
 * Return true and store a CRC-32/ISO-HDLC value on success.
 * Return false for a non-level, invalid state, or an unsupported thinker.
 * If error is non-NULL, it receives NULL on success or a static short code.
 * The function does not allocate and does not modify the game state.
 */
boolean D_BenchmarkStateCRC(uint32_t *crc, const char **error);

#endif
