#ifndef D_BENCH_H
#define D_BENCH_H

#include <stdint.h>

#include "doomtype.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    boolean valid;
    const char *error;
    uint32_t gametics;
    uint32_t state_crc32;
    uint32_t samples;
    uint32_t tic_us_min;
    uint32_t tic_us_p50;
    uint32_t tic_us_p95;
    uint32_t tic_us_p99;
    uint32_t tic_us_max;
    uint64_t elapsed_us;
    uint64_t tic_us_sum;
} d_benchmark_result_t;

void D_BenchmarkReset(void);
boolean D_BenchmarkCommandAt(uint64_t now_us, int gametic);
void D_BenchmarkMarkerAt(uint64_t now_us, int gametic);
void D_BenchmarkAbortAt(uint64_t now_us, const char *error);
boolean D_BenchmarkDone(void);
void D_BenchmarkFinish(int gametic);

uint64_t I_BenchmarkNowUS(void);
void I_BenchmarkReport(const d_benchmark_result_t *result);

#ifdef __cplusplus
}
#endif

#endif
