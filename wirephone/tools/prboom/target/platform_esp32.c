#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "d_bench.h"
#include "d_bench_state.h"
#include "d_main.h"
#include "doomdef.h"
#include "doomstat.h"
#include "i_main.h"
#include "i_sound.h"
#include "i_system.h"
#include "i_video.h"
#include "info.h"
#include "m_argv.h"
#include "sounds.h"
#include "w_wad.h"
#include "z_zone.h"
#include "WiphonePrBoomProfile.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rom/ets_sys.h"
#include "soc/soc_memory_layout.h"

#if WIPHONE_PRBOOM_STATE_CRC_FORMAT != D_BENCHMARK_STATE_CRC_FORMAT
#error "benchmark profile state CRC format mismatch"
#endif
#if WIPHONE_PRBOOM_TIMING_CAPACITY != 8192u
#error "benchmark timing capacity mismatch"
#endif

int snd_card;
int mus_card;
int snd_samplerate = 44100;

static const char executable_dir[] = "/";
static uint64_t time_origin_us;
static d_benchmark_result_t pending_result;
static boolean pending_report;
static boolean pre_heap_valid;
static boolean timing_in_psram;
static boolean states_in_psram;
static boolean mobjinfo_in_psram;
static boolean mutable_tables_match_rom;
static boolean wad_metadata_in_psram;
static boolean zone_in_psram;
static unsigned zone_allocation_count;
static size_t zone_allocation_bytes;
static size_t stack_free_bytes;
static size_t internal_free_bytes;
static size_t internal_largest_bytes;
static size_t psram_free_bytes;
static size_t psram_largest_bytes;

extern void D_DoomMain(void);
extern boolean D_TargetMutableTablesMatchROM(void);
extern void W_TargetShutdown(void);

static void StopCurrentTask(void) __attribute__((noreturn));
static void StopCurrentTask(void)
{
    for (;;)
        vTaskDelay(portMAX_DELAY);
}

void I_TargetFatal(const char *message)
{
    char clean[160];
    size_t index = 0;

    if (message != NULL)
        while (message[index] != '\0' && index + 1 < sizeof(clean))
        {
            char value = message[index];
            clean[index] = value == '\r' || value == '\n' || value == ',' ? ' ' : value;
            ++index;
        }
    if (index == 0)
        memcpy(clean, "UNKNOWN", sizeof("UNKNOWN"));
    else
        clean[index] = '\0';
    printf("PRBOOM_FATAL,V1,error=%s\n", clean);
    fflush(stdout);
    StopCurrentTask();
}

void I_Init(void)
{
}

void I_SafeExit(int rc)
{
    char message[32];
    snprintf(message, sizeof(message), "SAFE_EXIT_%d", rc);
    I_TargetFatal(message);
}

const char *I_DoomExeDir(void)
{
    return executable_dir;
}

const char *I_SigString(char *buffer, size_t size, int signum)
{
    (void)signum;
    if (size != 0)
    {
        strncpy(buffer, "signal", size - 1);
        buffer[size - 1] = '\0';
    }
    return buffer;
}

int I_GetTimeMS(void)
{
    return (int)(((uint64_t)esp_timer_get_time() - time_origin_us) / UINT64_C(1000));
}

int I_GetTime(void)
{
    return (int)((((uint64_t)esp_timer_get_time() - time_origin_us) * TICRATE) /
                 UINT64_C(1000000));
}

void I_uSleep(unsigned long usecs)
{
    if (usecs >= 1000ul)
    {
        const uint64_t tick_us = (uint64_t)portTICK_PERIOD_MS * UINT64_C(1000);
        const uint64_t ticks = ((uint64_t)usecs + tick_us - 1u) / tick_us;
        vTaskDelay((TickType_t)ticks);
    }
    else if (usecs != 0)
        ets_delay_us((uint32_t)usecs);
}

bool I_StartDisplay(void)
{
    return false;
}

void I_EndDisplay(void)
{
}

void I_InitGraphics(void)
{
    I_TargetFatal("VIDEO_INIT");
}

void I_UpdateVideoMode(void)
{
    I_TargetFatal("VIDEO_MODE");
}

void I_ShutdownGraphics(void)
{
}

void I_SetPalette(int palette)
{
    (void)palette;
}

void I_UpdateNoBlit(void)
{
}

void I_FinishUpdate(void)
{
}

void I_StartTic(void)
{
}

void I_StartFrame(void)
{
}

void I_InitSound(void)
{
}

void I_ShutdownSound(void)
{
}

void I_SetChannels(void)
{
}

int I_GetSfxLumpNum(sfxinfo_t *sfxinfo)
{
    return W_GetNumForName(sfxinfo->name);
}

int I_StartSound(int id, int channel, int volume, int separation, int pitch,
                 int priority)
{
    (void)id;
    (void)channel;
    (void)volume;
    (void)separation;
    (void)pitch;
    (void)priority;
    return 0;
}

void I_StopSound(int handle)
{
    (void)handle;
}

bool I_SoundIsPlaying(int handle)
{
    (void)handle;
    return false;
}

bool I_AnySoundStillPlaying(void)
{
    return false;
}

void I_UpdateSoundParams(int handle, int volume, int separation, int pitch)
{
    (void)handle;
    (void)volume;
    (void)separation;
    (void)pitch;
}

void I_InitMusic(void)
{
}

void I_ShutdownMusic(void)
{
}

void I_UpdateMusic(void)
{
}

void I_SetMusicVolume(int volume)
{
    (void)volume;
}

void I_PauseSong(int handle)
{
    (void)handle;
}

void I_ResumeSong(int handle)
{
    (void)handle;
}

int I_RegisterSong(const void *data, size_t length)
{
    (void)data;
    (void)length;
    return 0;
}

void I_PlaySong(int handle, int looping)
{
    (void)handle;
    (void)looping;
}

void I_StopSong(int handle)
{
    (void)handle;
}

void I_UnRegisterSong(int handle)
{
    (void)handle;
}

uint64_t I_BenchmarkNowUS(void)
{
    return (uint64_t)esp_timer_get_time();
}

void I_BenchmarkReport(const d_benchmark_result_t *result)
{
    if (pending_report)
        I_TargetFatal("DUPLICATE_REPORT");
    pending_result = *result;
    stack_free_bytes =
        (size_t)uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
    pre_heap_valid = heap_caps_check_integrity_all(false);
    timing_in_psram = D_BenchmarkTimingInPsram();
    states_in_psram = states != NULL && esp_ptr_external_ram(states);
    mobjinfo_in_psram = mobjinfo != NULL && esp_ptr_external_ram(mobjinfo);
    mutable_tables_match_rom = D_TargetMutableTablesMatchROM();
    wad_metadata_in_psram = lumpinfo != NULL && esp_ptr_external_ram(lumpinfo);
    zone_in_psram = Z_TargetAllInPsram();
    zone_allocation_count = Z_TargetAllocationCount();
    zone_allocation_bytes = Z_TargetAllocationBytes();
    internal_free_bytes =
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    internal_largest_bytes =
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    psram_free_bytes =
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    psram_largest_bytes =
        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    pending_report = true;
}

static boolean CheckFrozenResult(const d_benchmark_result_t *result)
{
    unsigned index;

    if (!result->valid || result->gametics != WIPHONE_PRBOOM_EXPECTED_GAMETICS ||
        result->commands != WIPHONE_PRBOOM_EXPECTED_COMMANDS ||
        result->markers != WIPHONE_PRBOOM_EXPECTED_MARKERS ||
        result->g_tickers != WIPHONE_PRBOOM_EXPECTED_GAMETICS ||
        result->p_tickers != WIPHONE_PRBOOM_EXPECTED_GAMETICS ||
        result->samples != WIPHONE_PRBOOM_EXPECTED_GAMETICS ||
        result->tic_us_sum != result->elapsed_us || result->elapsed_us == 0 ||
        result->state_crc_format != WIPHONE_PRBOOM_STATE_CRC_FORMAT ||
        !WIPHONE_PRBOOM_EXPECTED_STATE_CRC_VALID ||
        result->state_crc32 != WIPHONE_PRBOOM_EXPECTED_STATE_CRC32)
        return false;
    if ((uint64_t)result->gametics * UINT64_C(1000000) <
        result->elapsed_us * WIPHONE_PRBOOM_MINIMUM_TICS_PER_SECOND)
        return false;
    for (index = 0; index < D_BENCHMARK_CHECKPOINT_COUNT; ++index)
        if (result->checkpoint_tics[index] != WIPHONE_PRBOOM_CHECKPOINT_TICS[index] ||
            result->checkpoint_crc32[index] != WIPHONE_PRBOOM_CHECKPOINT_CRC32[index])
            return false;
    return true;
}

void WiPhonePrBoomRun(void)
{
    static char argument0[] = "prboom";
    static char argument1[] = "-iwad";
    static char argument2[] = WIPHONE_PRBOOM_WAD_VFS_PATH;
    static char argument3[] = "-timedemo";
    static char argument4[] = "demo1";
    static char argument5[] = "-nodraw";
    static char argument6[] = "-noblit";
    static char argument7[] = "-nosound";
    static char argument8[] = "-config";
    static char argument9[] = "/dev/null";
    static char *arguments[] = {
        argument0, argument1, argument2, argument3, argument4,
        argument5, argument6, argument7, argument8, argument9
    };

    myargc = (int)(sizeof(arguments) / sizeof(arguments[0]));
    myargv = (const char *const *)arguments;
    time_origin_us = (uint64_t)esp_timer_get_time();
    Z_Init();
    D_DoomMain();
    if (!pending_report)
        I_TargetFatal("NO_REPORT");
    W_TargetShutdown();
    D_BenchmarkShutdown();
    Z_Close();
    states = NULL;
    mobjinfo = NULL;
}

void WiPhonePrBoomFinalize(const char *cleanup_error)
{
    const d_benchmark_result_t *result = &pending_result;
    const boolean post_heap_valid = heap_caps_check_integrity_all(false);
    const boolean frozen_valid = CheckFrozenResult(result);
    const boolean released_valid = !D_BenchmarkTimingInPsram() &&
        Z_TargetAllocationCount() == 0 && Z_TargetAllocationBytes() == 0 &&
        lumpinfo == NULL && states == NULL && mobjinfo == NULL;
    const boolean memory_valid = pre_heap_valid && post_heap_valid &&
        released_valid &&
        timing_in_psram && states_in_psram && mobjinfo_in_psram &&
        mutable_tables_match_rom &&
        wad_metadata_in_psram && zone_in_psram &&
        zone_allocation_count != 0 && zone_allocation_bytes != 0 &&
        stack_free_bytes >= WIPHONE_PRBOOM_MINIMUM_STACK_FREE_BYTES &&
        internal_free_bytes >= WIPHONE_PRBOOM_MINIMUM_INTERNAL_FREE_BYTES &&
        internal_largest_bytes >= WIPHONE_PRBOOM_MINIMUM_INTERNAL_LARGEST_BYTES &&
        psram_free_bytes != 0 && psram_largest_bytes != 0;
    const boolean cleanup_valid = cleanup_error == NULL;
    const boolean pass = frozen_valid && memory_valid && cleanup_valid;
    const char *error = result->error;
    uint64_t tps_milli = 0;

    if (result->elapsed_us != 0)
        tps_milli = (uint64_t)result->gametics * UINT64_C(1000000000) /
                    result->elapsed_us;
    if (error == NULL && !frozen_valid)
        error = "FROZEN_CONTRACT";
    if (error == NULL && !memory_valid)
        error = "MEMORY_CONTRACT";
    if (error == NULL && !cleanup_valid)
        error = cleanup_error;

    printf(
        "PRBOOM_BENCH,V1,status=%s,error=%s,pid=%s,pc=%08" PRIX32
        ",bid=%s,sid=%s,gametics=%" PRIu32 ",commands=%" PRIu32 ",marker=%" PRIu32
        ",g_tickers=%" PRIu32 ",p_tickers=%" PRIu32
        ",elapsed_us=%" PRIu64 ",tps_milli=%" PRIu64
        ",state_crc_format=%" PRIu32 ",state_crc=%08" PRIX32
        ",checkpoints=%" PRIu32 ":%08" PRIX32 ";%" PRIu32 ":%08" PRIX32
        ";%" PRIu32 ":%08" PRIX32 ";%" PRIu32 ":%08" PRIX32
        ";%" PRIu32 ":%08" PRIX32 ";%" PRIu32 ":%08" PRIX32,
        pass ? "PASS" : "FAIL",
        error != NULL ? error : "-",
        WIPHONE_PRBOOM_PROFILE_ID,
        (uint32_t)WIPHONE_PRBOOM_PROFILE_CRC32,
        WIPHONE_PRBOOM_BUILD_ID,
        WIPHONE_PRBOOM_SOURCE_SHA256,
        result->gametics, result->commands, result->markers,
        result->g_tickers, result->p_tickers,
        result->elapsed_us, tps_milli,
        result->state_crc_format, result->state_crc32,
        result->checkpoint_tics[0], result->checkpoint_crc32[0],
        result->checkpoint_tics[1], result->checkpoint_crc32[1],
        result->checkpoint_tics[2], result->checkpoint_crc32[2],
        result->checkpoint_tics[3], result->checkpoint_crc32[3],
        result->checkpoint_tics[4], result->checkpoint_crc32[4],
        result->checkpoint_tics[5], result->checkpoint_crc32[5]);
    printf(
        ",samples=%" PRIu32 ",sum_us=%" PRIu64
        ",min_us=%" PRIu32 ",p50_us=%" PRIu32 ",p95_us=%" PRIu32
        ",p99_us=%" PRIu32 ",max_us=%" PRIu32
        ",stack_free=%u,heap_ok=%u,internal_free=%u,internal_largest=%u"
        ",psram_free=%u,psram_largest=%u,psram_policy=%s"
        ",psram_zone_count=%u,psram_zone_bytes=%u,timing_psram=%u"
        ",states_psram=%u,mobjinfo_psram=%u,tables_rom=%u,wadmeta_psram=%u,framebuffer_bytes=0"
        ",video=0,audio=0,network=0\n",
        result->samples, result->tic_us_sum,
        result->tic_us_min, result->tic_us_p50, result->tic_us_p95,
        result->tic_us_p99, result->tic_us_max,
        (unsigned)stack_free_bytes,
        pre_heap_valid && post_heap_valid ? 1u : 0u,
        (unsigned)internal_free_bytes, (unsigned)internal_largest_bytes,
        (unsigned)psram_free_bytes, (unsigned)psram_largest_bytes,
        WIPHONE_PRBOOM_PSRAM_POLICY,
        zone_allocation_count, (unsigned)zone_allocation_bytes,
        timing_in_psram ? 1u : 0u, states_in_psram ? 1u : 0u,
        mobjinfo_in_psram ? 1u : 0u, mutable_tables_match_rom ? 1u : 0u,
        wad_metadata_in_psram ? 1u : 0u);
    fflush(stdout);
}
