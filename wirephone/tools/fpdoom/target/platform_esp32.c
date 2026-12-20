#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d_bench.h"
#include "d_bench_state.h"
#include "doomdef.h"
#include "doomstat.h"
#include "d_ticcmd.h"
#include "i_system.h"
#include "info.h"
#include "m_argv.h"
#include "WiphoneDoomProfile.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/soc_memory_layout.h"

#if WIPHONE_DOOM_STATE_CRC_FORMAT != D_BENCHMARK_STATE_CRC_FORMAT
#error "benchmark profile state CRC format mismatch"
#endif

static uint64_t time_epoch_us;
static byte *zone_base;
static boolean report_received;

int screenheight = 200;
int patch_yadd = 0;

extern void D_DoomMain(void);

static void stop_task(void)
{
    for (;;)
        vTaskDelay(portMAX_DELAY);
}

byte *I_ZoneBase(int *size)
{
    *size = WIPHONE_DOOM_ZONE_BYTES;
    zone_base = heap_caps_malloc((size_t)*size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!zone_base || !esp_ptr_external_ram(zone_base))
        I_Error("PSRAM zone allocation failed");
    return zone_base;
}

void *framebuffer_init(unsigned size)
{
    (void)size;
    I_Error("headless framebuffer allocation attempted");
    return NULL;
}

int I_GetTime(void)
{
    uint64_t now = (uint64_t)esp_timer_get_time();
    if (!time_epoch_us)
        time_epoch_us = now;
    return (int)(((now - time_epoch_us) * TICRATE) / 1000000u);
}

uint64_t I_BenchmarkNowUS(void)
{
    return (uint64_t)esp_timer_get_time();
}

void I_BenchmarkReport(const d_benchmark_result_t *result)
{
    const char *error = result->error;
    uint64_t tics_per_second_milli = 0;
    size_t stack_free = uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
    boolean heap_valid = heap_caps_check_integrity_all(false);
    boolean profile_valid = result->gametics == WIPHONE_DOOM_EXPECTED_GAMETICS &&
        WIPHONE_DOOM_EXPECTED_STATE_CRC_VALID &&
        result->state_crc32 == WIPHONE_DOOM_EXPECTED_STATE_CRC32;
    boolean performance_valid = result->elapsed_us &&
        (uint64_t)result->gametics * 1000000u >=
            result->elapsed_us * WIPHONE_DOOM_MINIMUM_TICS_PER_SECOND;

    if (result->elapsed_us)
        tics_per_second_milli =
            (uint64_t)result->gametics * 1000000000u / result->elapsed_us;
    if (!error && !WIPHONE_DOOM_EXPECTED_STATE_CRC_VALID)
        error = "PREFREEZE";
    else if (!error && result->gametics != WIPHONE_DOOM_EXPECTED_GAMETICS)
        error = "GAMETICS";
    else if (!error && result->state_crc32 != WIPHONE_DOOM_EXPECTED_STATE_CRC32)
        error = "STATE_CRC";
    else if (!error && !performance_valid)
        error = "PERFORMANCE";
    else if (!error && (!heap_valid || !zone_base || !esp_ptr_external_ram(zone_base)))
        error = "HEAP";
    else if (!error && stack_free < 4096u)
        error = "STACK";

    printf(
        "FPDOOM_BENCH,V1,status=%s,error=%s,pid=%s,pc=%08" PRIX32
        ",gametics=%" PRIu32 ",elapsed_us=%" PRIu64 ",tps_milli=%" PRIu64
        ",state_crc=%08" PRIX32 ",samples=%" PRIu32 ",sum_us=%" PRIu64
        ",min_us=%" PRIu32 ",p50_us=%" PRIu32 ",p95_us=%" PRIu32
        ",p99_us=%" PRIu32 ",max_us=%" PRIu32
        ",zone_bytes=%u,stack_free=%u,heap_ok=%u,internal_free=%u"
        ",internal_largest=%u,psram_free=%u,psram_largest=%u"
        ",video=0,audio=0,network=0\n",
        result->valid && profile_valid && performance_valid && heap_valid &&
                stack_free >= 4096u
            ? "PASS" : "FAIL",
        error ? error : "-",
        WIPHONE_DOOM_PROFILE_ID,
        (uint32_t)WIPHONE_DOOM_PROFILE_CRC32,
        result->gametics,
        result->elapsed_us,
        tics_per_second_milli,
        result->state_crc32,
        result->samples,
        result->tic_us_sum,
        result->tic_us_min,
        result->tic_us_p50,
        result->tic_us_p95,
        result->tic_us_p99,
        result->tic_us_max,
        WIPHONE_DOOM_ZONE_BYTES,
        (unsigned)stack_free,
        heap_valid ? 1u : 0u,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    fflush(stdout);
    report_received = true;
}

void I_Init(void) { }
void I_StartFrame(void) { }
void I_StartTic(void) { }
void I_Tactile(int on, int off, int total) { (void)on; (void)off; (void)total; }
void I_BeginRead(void) { }
void I_EndRead(void) { }
void I_WaitVBL(int count) { (void)count; }

ticcmd_t *I_BaseTiccmd(void)
{
    static ticcmd_t command;
    return &command;
}

byte *I_AllocLow(int length)
{
    byte *memory = heap_caps_calloc(1, (size_t)length, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!memory)
        I_Error("internal allocation failed");
    return memory;
}

void I_InitGraphics(void) { }
void I_ShutdownGraphics(void) { }
void I_SetPalette(byte *palette) { (void)palette; }
void I_UpdateNoBlit(void) { }
void I_FinishUpdate(void) { }
void I_ReadScreen(byte *screen)
{
    (void)screen;
    I_Error("headless screen read attempted");
}

void I_Quit(void)
{
    stop_task();
}

void I_Error(char *format, ...)
{
    char message[160];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    printf("FPDOOM_FATAL,V1,error=%s\n", message);
    fflush(stdout);
    stop_task();
}

void WiPhoneDoomRun(void)
{
    static char argument0[] = "fpdoom";
    static char argument1[] = "-timedemo";
    static char argument2[] = "demo1";
    static char argument3[] = "-nodraw";
    static char argument4[] = "-nosound";
    static char *arguments[] = {
        argument0, argument1, argument2, argument3, argument4
    };

    myargc = sizeof(arguments) / sizeof(arguments[0]);
    myargv = arguments;
    if (!D_BenchmarkInitStateTables())
        I_Error("PSRAM state table allocation failed");
    D_DoomMain();
    if (!report_received)
    {
        printf("FPDOOM_FATAL,V1,error=NO_REPORT\n");
        fflush(stdout);
    }
    stop_task();
}
