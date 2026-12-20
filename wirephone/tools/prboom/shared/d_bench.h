#ifndef PRBOOM_D_BENCH_H
#define PRBOOM_D_BENCH_H

#include <stdint.h>

#include "doomtype.h"
#include "d_bench_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define D_BENCHMARK_CHECKPOINT_COUNT 6u
#define D_BENCHMARK_RNGSEED UINT32_C(1993)

typedef struct
{
    boolean valid;
    const char *error;
    uint32_t gametics;
    uint32_t commands;
    uint32_t markers;
    uint32_t g_tickers;
    uint32_t p_tickers;
    uint32_t state_crc_format;
    uint32_t state_crc32;
    uint32_t samples;
    uint32_t tic_us_min;
    uint32_t tic_us_p50;
    uint32_t tic_us_p95;
    uint32_t tic_us_p99;
    uint32_t tic_us_max;
    uint64_t elapsed_us;
    uint64_t tic_us_sum;
    uint32_t checkpoint_tics[D_BENCHMARK_CHECKPOINT_COUNT];
    uint32_t checkpoint_crc32[D_BENCHMARK_CHECKPOINT_COUNT];
} d_benchmark_result_t;

void D_BenchmarkReset(void);
boolean D_BenchmarkCommandAt(uint64_t now_us, int gametic);
void D_BenchmarkGTickerCompleted(void);
void D_BenchmarkPTickerCompleted(void);
void D_BenchmarkMarkerAt(uint64_t now_us, int gametic);
void D_BenchmarkCheckpoint(int gametic);
void D_BenchmarkAbortAt(uint64_t now_us, const char *error);
boolean D_BenchmarkDone(void);
void D_BenchmarkFinish(int gametic);

#ifdef WIPHONE_ESP32_TARGET
boolean D_BenchmarkTimingInPsram(void);
void D_BenchmarkShutdown(void);
#endif

uint64_t I_BenchmarkNowUS(void);
void I_BenchmarkReport(const d_benchmark_result_t *result);

#ifdef __cplusplus
}
#endif

#endif
