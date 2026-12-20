#define _POSIX_C_SOURCE 200809L

#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "d_bench.h"
#include "doomdef.h"
#include "doomstat.h"
#include "d_ticcmd.h"
#include "i_system.h"
#include "m_argv.h"

#define ZONE_BYTES (3 * 1024 * 1024)

extern void D_DoomMain(void);

int screenheight = 200;
int patch_yadd = 0;

static uint64_t time_epoch_us;
static boolean report_received;
static boolean report_valid;

static uint64_t monotonic_us(void)
{
    struct timespec value;
    if (clock_gettime(CLOCK_MONOTONIC, &value) != 0)
    {
        perror("clock_gettime");
        exit(2);
    }
    return (uint64_t)value.tv_sec * 1000000u + (uint64_t)value.tv_nsec / 1000u;
}

byte *I_ZoneBase(int *size)
{
    byte *zone;

    *size = ZONE_BYTES;
    zone = malloc((size_t)*size);
    if (!zone)
    {
        fprintf(stderr, "FPDOOM_ERROR: zone allocation failed\n");
        exit(2);
    }
    return zone;
}

void *framebuffer_init(unsigned size)
{
    (void)size;
    I_Error("headless framebuffer allocation attempted");
    return NULL;
}

int I_GetTime(void)
{
    uint64_t now = monotonic_us();
    if (!time_epoch_us)
        time_epoch_us = now;
    return (int)(((now - time_epoch_us) * TICRATE) / 1000000u);
}

uint64_t I_BenchmarkNowUS(void)
{
    return monotonic_us();
}

void I_BenchmarkReport(const d_benchmark_result_t *result)
{
    double tics_per_second = result->elapsed_us
        ? (double)result->gametics * 1000000.0 / (double)result->elapsed_us
        : 0.0;

    printf(
        "FPDOOM_BENCH,V1,status=%s,error=%s,gametics=%" PRIu32
        ",elapsed_us=%" PRIu64 ",tics_per_second=%.3f,state_crc=%08" PRIX32
        ",samples=%" PRIu32 ",sum_us=%" PRIu64
        ",min_us=%" PRIu32 ",p50_us=%" PRIu32 ",p95_us=%" PRIu32
        ",p99_us=%" PRIu32 ",max_us=%" PRIu32
        ",zone_bytes=%u,framebuffer_bytes=0\n",
        result->valid ? "PASS" : "FAIL",
        result->error ? result->error : "-",
        result->gametics,
        result->elapsed_us,
        tics_per_second,
        result->state_crc32,
        result->samples,
        result->tic_us_sum,
        result->tic_us_min,
        result->tic_us_p50,
        result->tic_us_p95,
        result->tic_us_p99,
        result->tic_us_max,
        ZONE_BYTES);
    fflush(stdout);
    report_received = true;
    report_valid = result->valid;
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
    byte *memory = malloc((size_t)length);
    if (!memory)
        I_Error("low allocation failed");
    memset(memory, 0, (size_t)length);
    return memory;
}

void I_InitGraphics(void) { }
void I_ShutdownGraphics(void) { }
void I_SetPalette(byte *palette) { (void)palette; }
void I_UpdateNoBlit(void) { }
void I_FinishUpdate(void) { }
void I_ReadScreen(byte *screen) { memset(screen, 0, 320u * 200u); }

void I_Quit(void)
{
    exit(0);
}

void I_Error(char *error, ...)
{
    va_list arguments;
    fprintf(stderr, "FPDOOM_ERROR: ");
    va_start(arguments, error);
    vfprintf(stderr, error, arguments);
    va_end(arguments);
    fputc('\n', stderr);
    exit(3);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    myargc = argc;
    myargv = argv;
    D_DoomMain();
    if (!report_received)
    {
        fprintf(stderr, "FPDOOM_ERROR: benchmark returned without report\n");
        return 4;
    }
    return report_valid ? 0 : 5;
}
