#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "d_bench.h"
#include "d_main.h"
#include "doomdef.h"
#include "i_main.h"
#include "i_sound.h"
#include "i_system.h"
#include "i_video.h"
#include "m_argv.h"
#include "sounds.h"
#include "v_video.h"
#include "w_wad.h"
#include "z_zone.h"

int snd_card;
int mus_card;
int snd_samplerate = 44100;

static char executable_dir[PATH_MAX] = ".";
static uint64_t clock_origin_us;
static unsigned video_calls;
static unsigned audio_calls;
static boolean host_report_seen;
static boolean host_report_valid;

static size_t HostFramebufferBytes(void)
{
    size_t total = 0;
    int index;
    for (index = 0; index < NUM_SCREENS; ++index)
        if (screens[index].data != NULL)
            total += (size_t)screens[index].byte_pitch * (size_t)screens[index].height;
    return total;
}

static uint64_t HostNowUS(void)
{
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
    {
        perror("clock_gettime");
        exit(2);
    }
    return (uint64_t)now.tv_sec * UINT64_C(1000000)
        + (uint64_t)now.tv_nsec / UINT64_C(1000);
}

static void HostSetExecutableDir(const char *argv0)
{
    const char *slash;
    size_t length;

    if (argv0 == NULL)
        return;
    slash = strrchr(argv0, '/');
    if (slash == NULL)
        return;
    length = (size_t)(slash - argv0);
    if (length == 0)
        length = 1;
    if (length >= sizeof(executable_dir))
    {
        fputs("executable path is too long\n", stderr);
        exit(2);
    }
    memcpy(executable_dir, argv0, length);
    executable_dir[length] = '\0';
}

int main(int argc, char **argv)
{
    HostSetExecutableDir(argc > 0 ? argv[0] : NULL);
    clock_origin_us = HostNowUS();
    myargc = argc;
    myargv = (const char *const *)argv;
    Z_Init();
    D_DoomMain();
    return host_report_seen && host_report_valid ? 0 : 2;
}

void I_Init(void)
{
}

void I_SafeExit(int rc)
{
    fflush(NULL);
    exit(rc);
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
    return (int)((HostNowUS() - clock_origin_us) / UINT64_C(1000));
}

int I_GetTime(void)
{
    return (int)(((HostNowUS() - clock_origin_us) * TICRATE) / UINT64_C(1000000));
}

void I_uSleep(unsigned long usecs)
{
    struct timespec request;

    request.tv_sec = (time_t)(usecs / 1000000ul);
    request.tv_nsec = (long)(usecs % 1000000ul) * 1000l;
    while (nanosleep(&request, &request) != 0 && errno == EINTR)
        ;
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
    ++video_calls;
    fputs("video initialization is disabled in the benchmark host\n", stderr);
    I_SafeExit(2);
}

void I_UpdateVideoMode(void)
{
    ++video_calls;
    fputs("video mode updates are disabled in the benchmark host\n", stderr);
    I_SafeExit(2);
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
    ++video_calls;
}

void I_FinishUpdate(void)
{
    ++video_calls;
}

void I_StartTic(void)
{
}

void I_StartFrame(void)
{
}

void I_InitSound(void)
{
    ++audio_calls;
}

void I_ShutdownSound(void)
{
}

void I_SetChannels(void)
{
    ++audio_calls;
}

int I_GetSfxLumpNum(sfxinfo_t *sfxinfo)
{
    ++audio_calls;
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
    ++audio_calls;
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
    ++audio_calls;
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
    ++audio_calls;
    return 0;
}

void I_PlaySong(int handle, int looping)
{
    (void)handle;
    (void)looping;
    ++audio_calls;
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
    return HostNowUS();
}

void I_BenchmarkReport(const d_benchmark_result_t *result)
{
    double tics_per_second = result->elapsed_us != 0
        ? (double)result->gametics * 1000000.0 / (double)result->elapsed_us
        : 0.0;
    size_t framebuffer_bytes = HostFramebufferBytes();
    const char *error = result->error;

    host_report_seen = true;
    host_report_valid = result->valid && framebuffer_bytes == 0
        && video_calls == 0 && audio_calls == 0;
    if (error == NULL && !host_report_valid)
        error = "SUBSYSTEM_CONTRACT";

    printf(
        "PRBOOM_BENCH,V1,status=%s,error=%s,gametics=%u,commands=%u,marker=%u,"
        "g_tickers=%u,p_tickers=%u,elapsed_us=%llu,tics_per_second=%.3f,"
        "state_crc_format=%u,state_crc=%08X,"
        "checkpoints=%u:%08X;%u:%08X;%u:%08X;%u:%08X;%u:%08X;%u:%08X",
        host_report_valid ? "PASS" : "FAIL",
        error != NULL ? error : "-",
        result->gametics,
        result->commands,
        result->markers,
        result->g_tickers,
        result->p_tickers,
        (unsigned long long)result->elapsed_us,
        tics_per_second,
        result->state_crc_format,
        result->state_crc32,
        result->checkpoint_tics[0], result->checkpoint_crc32[0],
        result->checkpoint_tics[1], result->checkpoint_crc32[1],
        result->checkpoint_tics[2], result->checkpoint_crc32[2],
        result->checkpoint_tics[3], result->checkpoint_crc32[3],
        result->checkpoint_tics[4], result->checkpoint_crc32[4],
        result->checkpoint_tics[5], result->checkpoint_crc32[5]);
    printf(
        ",samples=%u,sum_us=%llu,min_us=%u,p50_us=%u,p95_us=%u,p99_us=%u,"
        "max_us=%u,framebuffer_bytes=%zu,video=%u,audio=%u,network=0\n",
        result->samples,
        (unsigned long long)result->tic_us_sum,
        result->tic_us_min,
        result->tic_us_p50,
        result->tic_us_p95,
        result->tic_us_p99,
        result->tic_us_max,
        framebuffer_bytes,
        video_calls,
        audio_calls);
    fflush(stdout);
}
