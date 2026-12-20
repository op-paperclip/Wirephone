#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "d_bench.h"
#include "d_bench_state.h"

#ifdef WIPHONE_ESP32_TARGET
#include "esp_heap_caps.h"
#include "soc/soc_memory_layout.h"
#endif

#define D_BENCHMARK_MAX_TICS 8192

#ifdef WIPHONE_ESP32_TARGET
static uint32_t *tic_us;
#else
static uint32_t tic_us[D_BENCHMARK_MAX_TICS];
#endif
static uint32_t command_count;
static uint32_t sample_count;
static uint64_t start_us;
static uint64_t previous_us;
static uint64_t end_us;
static uint64_t sample_sum;
static const char *benchmark_error;
static boolean benchmark_started;
static boolean benchmark_done;

static boolean D_BenchmarkAddSample(uint64_t now_us)
{
    uint64_t delta;

    if (now_us < previous_us)
    {
        D_BenchmarkAbortAt(now_us, "CLOCK_REVERSED");
        return false;
    }
    if (sample_count >= D_BENCHMARK_MAX_TICS)
    {
        D_BenchmarkAbortAt(now_us, "TOO_MANY_TICS");
        return false;
    }

    delta = now_us - previous_us;
    if (delta > UINT32_MAX)
    {
        D_BenchmarkAbortAt(now_us, "TIC_TIME_OVERFLOW");
        return false;
    }

    tic_us[sample_count++] = (uint32_t)delta;
    sample_sum += delta;
    previous_us = now_us;
    return true;
}

#ifdef WIPHONE_ESP32_TARGET
static boolean D_BenchmarkEnsureTimingBuffer(void)
{
    size_t size = sizeof(*tic_us) * D_BENCHMARK_MAX_TICS;

    if (!tic_us)
        tic_us = (uint32_t *)heap_caps_malloc(
            size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tic_us || !esp_ptr_external_ram(tic_us))
    {
        if (tic_us)
            heap_caps_free(tic_us);
        tic_us = NULL;
        return false;
    }
    return true;
}
#endif

void D_BenchmarkReset(void)
{
    command_count = 0;
    sample_count = 0;
    start_us = 0;
    previous_us = 0;
    end_us = 0;
    sample_sum = 0;
    benchmark_error = NULL;
    benchmark_started = false;
    benchmark_done = false;
#ifdef WIPHONE_ESP32_TARGET
    if (!D_BenchmarkEnsureTimingBuffer())
    {
        benchmark_error = "TIMING_PSRAM";
        benchmark_done = true;
    }
#endif
}

boolean D_BenchmarkCommandAt(uint64_t now_us, int gametic)
{
    if (benchmark_done)
        return false;
    if (gametic < 0 || (uint32_t)gametic != command_count)
    {
        D_BenchmarkAbortAt(now_us, "GAMETIC_SEQUENCE");
        return false;
    }

    if (!benchmark_started)
    {
        benchmark_started = true;
        start_us = now_us;
        previous_us = now_us;
    }
    else if (!D_BenchmarkAddSample(now_us))
        return false;

    command_count++;
    return true;
}

void D_BenchmarkMarkerAt(uint64_t now_us, int gametic)
{
    if (benchmark_done)
        return;
    if (!benchmark_started)
    {
        D_BenchmarkAbortAt(now_us, "MARKER_BEFORE_FIRST_TIC");
        return;
    }
    if (gametic < 0 || (uint32_t)gametic != command_count)
    {
        D_BenchmarkAbortAt(now_us, "MARKER_GAMETIC");
        return;
    }
    if (!D_BenchmarkAddSample(now_us))
        return;

    end_us = now_us;
    benchmark_done = true;
}

void D_BenchmarkAbortAt(uint64_t now_us, const char *error)
{
    if (benchmark_done)
        return;
    end_us = now_us;
    benchmark_error = error ? error : "UNKNOWN";
    benchmark_done = true;
}

boolean D_BenchmarkDone(void)
{
    return benchmark_done;
}

static int D_BenchmarkCompareU32(const void *left, const void *right)
{
    uint32_t a = *(const uint32_t *)left;
    uint32_t b = *(const uint32_t *)right;
    return a < b ? -1 : a > b;
}

static uint32_t D_BenchmarkPercentile(unsigned percentile)
{
    uint64_t rank = (uint64_t)sample_count * percentile + 99u;
    size_t index = (size_t)(rank / 100u - 1u);
    return tic_us[index];
}

void D_BenchmarkFinish(int gametic)
{
    d_benchmark_result_t result;
    const char *state_error = NULL;

    memset(&result, 0, sizeof(result));
    result.error = benchmark_error;
    result.gametics = gametic < 0 ? 0u : (uint32_t)gametic;
    result.samples = sample_count;
    result.elapsed_us = benchmark_started && end_us >= start_us ? end_us - start_us : 0;
    result.tic_us_sum = sample_sum;

    if (!benchmark_done && !result.error)
        result.error = "NOT_DONE";
    if (!result.error && result.gametics != command_count)
        result.error = "FINAL_GAMETIC";
    if (!result.error && sample_count != command_count)
        result.error = "SAMPLE_COUNT";
    if (!result.error && result.elapsed_us != sample_sum)
        result.error = "TIME_SUM";

    if (!result.error && !D_BenchmarkStateCRC(&result.state_crc32, &state_error))
        result.error = state_error ? state_error : "STATE_UNSUPPORTED";

    if (sample_count)
    {
        qsort(tic_us, sample_count, sizeof(tic_us[0]), D_BenchmarkCompareU32);
        result.tic_us_min = tic_us[0];
        result.tic_us_p50 = D_BenchmarkPercentile(50);
        result.tic_us_p95 = D_BenchmarkPercentile(95);
        result.tic_us_p99 = D_BenchmarkPercentile(99);
        result.tic_us_max = tic_us[sample_count - 1];
    }

    result.valid = result.error == NULL;
    I_BenchmarkReport(&result);
}
