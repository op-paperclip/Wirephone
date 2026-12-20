#ifndef PRBOOM_D_BENCH_STATE_H
#define PRBOOM_D_BENCH_STATE_H

#include <stdint.h>

#include "doomtype.h"

/* Retro-Go PrBoom canonical gameplay and spatial-chain field stream. */
#define D_BENCHMARK_STATE_CRC_FORMAT 3u

boolean D_BenchmarkStateCRC(uint32_t *crc, const char **error);

#endif
