#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "d_event.h"
#include "d_main.h"
#include "doomdef.h"
#include "doomstat.h"
#include "g_game.h"
#include "i_main.h"
#include "i_sound.h"
#include "i_system.h"
#include "i_video.h"
#include "m_argv.h"
#include "r_fps.h"
#include "sounds.h"
#include "st_stuff.h"
#include "v_video.h"
#include "w_wad.h"
#include "z_zone.h"
#include "WiPhonePrBoomHardware.h"
#include "WiphonePrBoomProfile.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rom/ets_sys.h"

int snd_card;
int mus_card;
int snd_samplerate = 22050;

static const char executable_dir[] = "/";
static uint64_t time_origin_us;
static uint64_t next_render_us;
static uint64_t display_frame_started_us;
static uint32_t last_render_us;
static uint32_t previous_keys;
static uint32_t skipped_frames;
static uint16_t display_palette[256];
static boolean palette_valid;
static boolean display_frame_open;
static uint64_t next_report_us;

extern void D_DoomMain(void);
extern int screenblocks;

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
    printf("PRBOOM_PLAY_FATAL,V1,error=%s\n", clean);
    fflush(stdout);
    StopCurrentTask();
}

static uint64_t ElapsedUS(void)
{
    uint64_t now = (uint64_t)esp_timer_get_time();
    if (time_origin_us == 0)
        time_origin_us = now;
    return now - time_origin_us;
}

void I_Init(void)
{
    snd_card = 0;
    mus_card = 0;
    movement_smooth = 0;
    screenblocks = 7;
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
    return (int)(ElapsedUS() / UINT64_C(1000));
}

int I_GetTime(void)
{
    return (int)(ElapsedUS() * TICRATE * (uint64_t)realtic_clock_rate /
                 UINT64_C(100000000));
}

void I_uSleep(unsigned long usecs)
{
    if (usecs >= 1000ul)
    {
        const uint64_t tick_us = (uint64_t)portTICK_PERIOD_MS * UINT64_C(1000);
        uint64_t ticks = ((uint64_t)usecs + tick_us - 1u) / tick_us;
        if (ticks == 0)
            ticks = 1;
        vTaskDelay((TickType_t)ticks);
    }
    else if (usecs != 0)
        ets_delay_us((uint32_t)usecs);
}

static boolean StartDisplayFrame(void)
{
    uint64_t now = (uint64_t)esp_timer_get_time();

    if (next_render_us == 0)
        next_render_us = now;
    if (now < next_render_us)
        return false;
    do
        next_render_us += UINT64_C(35000);
    while (next_render_us <= now);
    display_frame_started_us = now;
    return true;
}

bool I_StartDisplay(void)
{
    if (display_frame_open)
        I_TargetFatal("DISPLAY_FRAME_NESTED");
    display_frame_open = StartDisplayFrame();
    return display_frame_open;
}

void I_EndDisplay(void)
{
}

void I_InitGraphics(void)
{
    int index;
    uint8_t *primary = WiPhonePrBoomDoomScreen();

    if (SCREENWIDTH != 320 || SCREENHEIGHT != 240 ||
        V_GetMode() != VID_MODE8 || primary == NULL)
        I_TargetFatal("VIDEO_MODE");

    for (index = 0; index < 3; ++index)
    {
        screens[index].width = SCREENWIDTH;
        screens[index].height = SCREENHEIGHT;
        screens[index].byte_pitch = SCREENWIDTH;
        screens[index].short_pitch = SCREENWIDTH / 2;
        screens[index].int_pitch = SCREENWIDTH / 4;
    }
    screens[0].data = primary;
    screens[0].not_on_heap = true;

    screens[4].width = SCREENWIDTH;
    screens[4].height = ST_SCALED_HEIGHT + 1;
    screens[4].byte_pitch = SCREENWIDTH;
    screens[4].short_pitch = SCREENWIDTH / 2;
    screens[4].int_pitch = SCREENWIDTH / 4;
}

void I_UpdateVideoMode(void)
{
    if (SCREENWIDTH != 320 || SCREENHEIGHT != 240 || V_GetMode() != VID_MODE8)
        I_TargetFatal("VIDEO_MODE_CHANGE");
}

void I_ShutdownGraphics(void)
{
}

void I_SetPalette(int palette)
{
    uint16_t *built = (uint16_t *)V_BuildPalette(palette, 16);
    int index;

    if (built == NULL)
        I_TargetFatal("PALETTE_MEMORY");
    for (index = 0; index < 256; ++index)
        display_palette[index] = (uint16_t)((built[index] << 8) |
                                            (built[index] >> 8));
    Z_Free(built);
    palette_valid = true;
}

void I_UpdateNoBlit(void)
{
}

void I_FinishUpdate(void)
{
    const char *error = NULL;
    boolean ready;

    if (!display_frame_open)
    {
        display_frame_open = StartDisplayFrame();
        if (!display_frame_open)
            return;
    }
    display_frame_open = false;
    last_render_us = (uint32_t)((uint64_t)esp_timer_get_time() -
                                display_frame_started_us);
    ready = WiPhonePrBoomDisplayReady(&error);
    if (error != NULL)
        I_TargetFatal(error);
    if (!ready)
    {
        ++skipped_frames;
        return;
    }
    if (!palette_valid || screens[0].data == NULL ||
        !WiPhonePrBoomPresent(screens[0].data, screens[0].byte_pitch,
                              display_palette, &error))
        I_TargetFatal(error != NULL ? error : "VIDEO_PRESENT");
}

static void PostKey(int code, boolean pressed)
{
    event_t event;
    memset(&event, 0, sizeof(event));
    event.type = pressed ? ev_keydown : ev_keyup;
    event.data1 = code;
    D_PostEvent(&event);
}

static void PostChangedKey(uint32_t changed, uint32_t current, int bit, int code)
{
    uint32_t mask = WIPHONE_PRBOOM_KEY_MASK(bit);
    if ((changed & mask) != 0)
        PostKey(code, (current & mask) != 0);
}

void I_StartTic(void)
{
    uint32_t current = WiPhonePrBoomReadKeys();
    uint32_t changed;
    int digit;

    if (gametic < 3)
    {
        previous_keys = 0;
        return;
    }
    changed = previous_keys ^ current;
    if (changed == 0)
        return;

    // Hardware landscape is viewed with the keypad on the right, so rotate
    // the physical direction cluster with the picture.
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_RIGHT, key_up);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_LEFT, key_down);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_UP, key_left);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_DOWN, key_right);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_OK, key_enter);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_BACK, key_escape);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_CALL, key_fire);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_END, key_use);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_SELECT, key_speed);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_0, key_strafe);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_ASTERISK, key_map);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_HASH, KEYD_PAUSE);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_F2, key_weapontoggle);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_F3, key_use);
    PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_F4, key_map);

    for (digit = 1; digit <= 9; ++digit)
        PostChangedKey(changed, current, WIPHONE_PRBOOM_KEY_0 + digit,
                       '0' + digit);

    if ((changed & WIPHONE_PRBOOM_KEY_MASK(WIPHONE_PRBOOM_KEY_F1)) != 0 &&
        (current & WIPHONE_PRBOOM_KEY_MASK(WIPHONE_PRBOOM_KEY_F1)) != 0)
        WiPhonePrBoomToggleOverlay();
    previous_keys = current;
}

void I_StartFrame(void)
{
    uint64_t now = (uint64_t)esp_timer_get_time();
    WiPhonePrBoomSetTelemetry((uint32_t)gametic, skipped_frames);
    if (next_report_us == 0)
        next_report_us = now + UINT64_C(5000000);
    if (now < next_report_us)
        return;
    do
        next_report_us += UINT64_C(5000000);
    while (next_report_us <= now);

    printf("PRBOOM_PLAY,V1,gametic=%d,frames=%" PRIu32
           ",fps_milli=%" PRIu32 ",tps_milli=%" PRIu32
           ",skipped=%" PRIu32 ",render_us=%" PRIu32
           ",stage_us=%" PRIu32 ",convert_us=%" PRIu32
           ",lcd_us=%" PRIu32
           ",stack_free=%u,lcd_stack_free=%u,heap_ok=%u"
           ",internal_free=%u,internal_largest=%u,psram_free=%u"
           ",psram_largest=%u\n",
           gametic, WiPhonePrBoomCompletedFrames(),
           WiPhonePrBoomVisualFpsMilli(), WiPhonePrBoomGameTpsMilli(),
           skipped_frames, last_render_us, WiPhonePrBoomLastStageUs(),
           WiPhonePrBoomLastConvertUs(), WiPhonePrBoomLastDisplayUs(),
           (unsigned)((size_t)uxTaskGetStackHighWaterMark(NULL) *
                      sizeof(StackType_t)),
           (unsigned)WiPhonePrBoomDisplayWorkerStackFree(),
           heap_caps_check_integrity_all(false) ? 1u : 0u,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL |
                                                       MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM |
                                                       MALLOC_CAP_8BIT));
    fflush(stdout);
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

void WiPhonePrBoomRun(void)
{
    static char argument0[] = "prboom";
    static char argument1[] = "-iwad";
    static char argument2[] = WIPHONE_PRBOOM_WAD_VFS_PATH;
    static char argument3[] = "-warp";
    static char argument4[] = "1";
    static char argument5[] = "1";
    static char argument6[] = "-skill";
    static char argument7[] = "3";
    static char argument8[] = "-nosound";
    static char argument9[] = "-config";
    static char argument10[] = "/dev/null";
    static char *arguments[] = {
        argument0, argument1, argument2, argument3, argument4, argument5,
        argument6, argument7, argument8, argument9, argument10
    };

    myargc = (int)(sizeof(arguments) / sizeof(arguments[0]));
    myargv = (const char *const *)arguments;
    SCREENWIDTH = 320;
    SCREENHEIGHT = 240;
    Z_Init();
    D_DoomMain();
    I_TargetFatal("DOOM_MAIN_RETURNED");
}
