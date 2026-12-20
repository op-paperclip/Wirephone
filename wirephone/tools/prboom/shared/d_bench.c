#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "d_bench.h"
#include "d_bench_state.h"

#ifdef WIPHONE_ESP32_TARGET
#include "esp_heap_caps.h"
#include "soc/soc_memory_layout.h"
#endif

#define D_BENCHMARK_MAX_TICS 8192u
#define D_BENCHMARK_EXPECTED_TICS 5026u
#define D_BENCHMARK_EXPECTED_MARKERS 1u

#ifdef WIPHONE_ESP32_TARGET
static uint32_t *tic_us;
#else
static uint32_t tic_us[D_BENCHMARK_MAX_TICS];
#endif
static uint32_t command_count;
static uint32_t marker_count;
static uint32_t g_ticker_count;
static uint32_t p_ticker_count;
static uint32_t sample_count;
static uint64_t start_us;
static uint64_t previous_us;
static uint64_t end_us;
static uint64_t sample_sum;
static uint64_t excluded_us;
static uint32_t checkpoint_crc32[D_BENCHMARK_CHECKPOINT_COUNT];
static boolean checkpoint_seen[D_BENCHMARK_CHECKPOINT_COUNT];
static const uint32_t checkpoint_tics[D_BENCHMARK_CHECKPOINT_COUNT] = {
    1u, 93u, 1000u, 2500u, 4000u, 5026u
};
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

    if (tic_us == NULL)
        tic_us = (uint32_t *)heap_caps_malloc(
            size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tic_us == NULL || !esp_ptr_external_ram(tic_us))
    {
        if (tic_us != NULL)
            heap_caps_free(tic_us);
        tic_us = NULL;
        return false;
    }
    return true;
}

boolean D_BenchmarkTimingInPsram(void)
{
    return tic_us != NULL && esp_ptr_external_ram(tic_us);
}

void D_BenchmarkShutdown(void)
{
    if (tic_us != NULL)
        heap_caps_free(tic_us);
    tic_us = NULL;
}
#endif

void D_BenchmarkReset(void)
{
    command_count = 0;
    marker_count = 0;
    g_ticker_count = 0;
    p_ticker_count = 0;
    sample_count = 0;
    start_us = 0;
    previous_us = 0;
    end_us = 0;
    sample_sum = 0;
    excluded_us = 0;
    memset(checkpoint_crc32, 0, sizeof(checkpoint_crc32));
    memset(checkpoint_seen, 0, sizeof(checkpoint_seen));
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

    ++command_count;
    return true;
}

void D_BenchmarkGTickerCompleted(void)
{
    if (!benchmark_started || benchmark_done)
        return;
    if (++g_ticker_count > D_BENCHMARK_EXPECTED_TICS)
        D_BenchmarkAbortAt(I_BenchmarkNowUS(), "G_TICKER_COUNT");
}

void D_BenchmarkPTickerCompleted(void)
{
    if (!benchmark_started || benchmark_done)
        return;
    if (++p_ticker_count > D_BENCHMARK_EXPECTED_TICS)
        D_BenchmarkAbortAt(I_BenchmarkNowUS(), "P_TICKER_COUNT");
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
    if (command_count != D_BENCHMARK_EXPECTED_TICS ||
        g_ticker_count != D_BENCHMARK_EXPECTED_TICS ||
        p_ticker_count != D_BENCHMARK_EXPECTED_TICS)
    {
        D_BenchmarkAbortAt(now_us, "MARKER_TICKERS");
        return;
    }
    if (!D_BenchmarkAddSample(now_us))
        return;

    marker_count = 1;
    end_us = now_us;
    benchmark_done = true;
}

void D_BenchmarkCheckpoint(int gametic)
{
    const char *state_error = NULL;
    uint64_t before_us;
    uint64_t after_us;
    uint64_t duration_us;
    unsigned index;

    if (!benchmark_started || benchmark_done || gametic < 0)
        return;
    for (index = 0; index < D_BENCHMARK_CHECKPOINT_COUNT; ++index)
        if ((uint32_t)gametic == checkpoint_tics[index])
            break;
    if (index == D_BENCHMARK_CHECKPOINT_COUNT)
        return;
    if (checkpoint_seen[index])
    {
        D_BenchmarkAbortAt(I_BenchmarkNowUS(), "CHECKPOINT_DUPLICATE");
        return;
    }

    before_us = I_BenchmarkNowUS();
    if (!D_BenchmarkStateCRC(&checkpoint_crc32[index], &state_error))
    {
        D_BenchmarkAbortAt(before_us,
                           state_error != NULL ? state_error : "CHECKPOINT_STATE");
        return;
    }
    after_us = I_BenchmarkNowUS();
    if (after_us < before_us)
    {
        D_BenchmarkAbortAt(after_us, "CLOCK_REVERSED");
        return;
    }
    duration_us = after_us - before_us;
    if (UINT64_MAX - previous_us < duration_us
        || UINT64_MAX - excluded_us < duration_us)
    {
        D_BenchmarkAbortAt(after_us, "CHECKPOINT_TIME_OVERFLOW");
        return;
    }
    previous_us += duration_us;
    excluded_us += duration_us;
    checkpoint_seen[index] = true;
}

void D_BenchmarkAbortAt(uint64_t now_us, const char *error)
{
    if (benchmark_done)
        return;
    end_us = now_us;
    benchmark_error = error != NULL ? error : "UNKNOWN";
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
    unsigned checkpoint;

    memset(&result, 0, sizeof(result));
    result.error = benchmark_error;
    result.gametics = gametic < 0 ? 0u : (uint32_t)gametic;
    result.commands = command_count;
    result.markers = marker_count;
    result.g_tickers = g_ticker_count;
    result.p_tickers = p_ticker_count;
    result.state_crc_format = D_BENCHMARK_STATE_CRC_FORMAT;
    result.samples = sample_count;
    result.elapsed_us = benchmark_started && end_us >= start_us
                                && end_us - start_us >= excluded_us
        ? end_us - start_us - excluded_us
        : 0;
    result.tic_us_sum = sample_sum;
    memcpy(result.checkpoint_tics, checkpoint_tics, sizeof(checkpoint_tics));
    memcpy(result.checkpoint_crc32, checkpoint_crc32, sizeof(checkpoint_crc32));

    if (!benchmark_done && result.error == NULL)
        result.error = "NOT_DONE";
    if (result.error == NULL && result.gametics != D_BENCHMARK_EXPECTED_TICS)
        result.error = "FINAL_GAMETIC";
    if (result.error == NULL && command_count != D_BENCHMARK_EXPECTED_TICS)
        result.error = "COMMAND_COUNT";
    if (result.error == NULL && marker_count != D_BENCHMARK_EXPECTED_MARKERS)
        result.error = "MARKER_COUNT";
    if (result.error == NULL && g_ticker_count != D_BENCHMARK_EXPECTED_TICS)
        result.error = "G_TICKER_COUNT";
    if (result.error == NULL && p_ticker_count != D_BENCHMARK_EXPECTED_TICS)
        result.error = "P_TICKER_COUNT";
    if (result.error == NULL && sample_count != D_BENCHMARK_EXPECTED_TICS)
        result.error = "SAMPLE_COUNT";
    if (result.error == NULL && result.elapsed_us != sample_sum)
        result.error = "TIME_SUM";
    if (result.error == NULL && result.elapsed_us == 0)
        result.error = "ZERO_ELAPSED";
    for (checkpoint = 0;
         result.error == NULL && checkpoint < D_BENCHMARK_CHECKPOINT_COUNT;
         ++checkpoint)
        if (!checkpoint_seen[checkpoint])
            result.error = "CHECKPOINT_MISSING";

    if (result.error == NULL
        && !D_BenchmarkStateCRC(&result.state_crc32, &state_error))
        result.error = state_error != NULL ? state_error : "STATE_UNSUPPORTED";
    if (result.error == NULL
        && checkpoint_tics[D_BENCHMARK_CHECKPOINT_COUNT - 1] == result.gametics
        && checkpoint_crc32[D_BENCHMARK_CHECKPOINT_COUNT - 1]
               != result.state_crc32)
        result.error = "FINAL_CHECKPOINT";

    if (sample_count != 0)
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
