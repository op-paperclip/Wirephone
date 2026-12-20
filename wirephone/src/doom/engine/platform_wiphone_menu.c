#include "wiphone_fpdoom_target.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../DoomBuildConfig.h"
#include "d_event.h"
#include "d_main.h"
#include "doomdef.h"
#include "doomstat.h"
#include "i_sound.h"
#include "i_system.h"
#include "info.h"
#include "m_argv.h"
#include "v_video.h"
#include "w_wad.h"
#include "z_zone.h"
#include "../DoomPlatform.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rom/ets_sys.h"

/* 2.5 MiB zone: leaves headroom in the mapped PSRAM window for the OPL music
 * player's parsed MIDI event lists (~150-200 KiB per song). A full 3 MiB zone
 * left only ~86 KiB free, which starved MIDI_LoadFile. E1M1 and the shareware
 * episode fit comfortably in 2.5 MiB. */
#define WIPHONE_FPDOOM_ZONE_BYTES (2560u * 1024u)
#define WIPHONE_FPDOOM_FRAMEBUFFER_BYTES (320u * 240u * 2u)

int screenheight = 240;
int patch_yadd = 0;

static uint64_t time_origin_us;
static uint64_t paused_at_us;
static uint32_t previous_keys;
static uint16_t display_palette[256];
static boolean palette_valid;
static boolean display_frame_open;
static byte *zone_base;
static int pending_keyup;
static ticcmd_t emptycmd;

extern char gamekeydown[256];

static uint64_t ElapsedUS(void)
{
    uint64_t now = (uint64_t)esp_timer_get_time();
    if (time_origin_us == 0)
        time_origin_us = now;
    return now - time_origin_us;
}

static boolean KeyHeld(uint32_t keys, int key)
{
    return (keys & WIPHONE_DOOM_KEY_MASK(key)) != 0;
}

static void PostKey(int code, boolean pressed)
{
    event_t event;
    memset(&event, 0, sizeof(event));
    event.type = pressed ? ev_keydown : ev_keyup;
    event.data1 = code;
    D_PostEvent(&event);
}

static void PostHeldKey(uint32_t previous, uint32_t current,
                        uint32_t physical_mask, int code)
{
    boolean was_pressed = (previous & physical_mask) != 0;
    boolean is_pressed = (current & physical_mask) != 0;
    if (was_pressed != is_pressed)
        PostKey(code, is_pressed);
}

static int CycleWeapon(int direction)
{
    player_t *player = &players[consoleplayer];
    weapontype_t current = player->readyweapon;
    weapontype_t next = current;
    static const char cycle[2][NUMWEAPONS] = {
        {
            wp_bfg, wp_chainsaw, wp_pistol, wp_supershotgun, wp_chaingun,
            wp_missile, wp_plasma, wp_fist, wp_shotgun
        },
        {
            wp_chainsaw, wp_shotgun, wp_supershotgun, wp_missile, wp_plasma,
            wp_bfg, wp_fist, wp_pistol, wp_chaingun
        }
    };

    do
    {
        ammotype_t ammo;
        next = (weapontype_t)cycle[direction][next];
        if (!player->weaponowned[next])
            continue;
        ammo = weaponinfo[next].ammo;
        if (ammo != am_noammo && player->ammo[ammo] <= 0)
            continue;
        if (next == wp_supershotgun && gamemode != commercial)
            continue;
        if (ammo == am_cell && gamemode == shareware)
            continue;
        return "123456713"[next];
    } while (next != current);
    return 0;
}

static void PostWeaponCycle(int direction)
{
    int key = CycleWeapon(direction);
    if (key != 0)
    {
        PostKey(key, true);
        pending_keyup = key;
    }
}

void WiPhoneDoomPlatformConfigure(void)
{
    static char argument0[] = "fpdoom";
    static char argument1[] = "-warp";
    static char argument2[] = "1";
    static char argument3[] = "1";
    static char argument4[] = "-skill";
    static char argument5[] = "3";
    static char argument6[] = "-config";
    static char argument7[] = "/dev/null";
    static char *arguments[] = {
        argument0, argument1, argument2, argument3,
        argument4, argument5, argument6, argument7
    };

    myargc = (int)(sizeof(arguments) / sizeof(arguments[0]));
    myargv = arguments;
    precache = false;
    if (!D_BenchmarkInitStateTables())
        I_Error("PSRAM state table allocation failed");
}

void WiPhoneDoomPlatformPause(void)
{
    I_PauseSoundOutput();
    if (paused_at_us == 0)
        paused_at_us = (uint64_t)esp_timer_get_time();
    display_frame_open = false;
}

void WiPhoneDoomPlatformResume(void)
{
    uint64_t now = (uint64_t)esp_timer_get_time();
    if (paused_at_us != 0 && time_origin_us != 0)
        time_origin_us += now - paused_at_us;
    paused_at_us = 0;
    display_frame_open = false;
    previous_keys = WiPhoneDoomReadKeys();
    I_ResumeSoundOutput();
}

byte *I_ZoneBase(int *size)
{
    if (size == NULL)
        I_Error("zone size pointer missing");
    if (zone_base != NULL)
        I_Error("zone initialized twice");

    *size = (int)WIPHONE_FPDOOM_ZONE_BYTES;
    zone_base = (byte *)heap_caps_malloc(
        WIPHONE_FPDOOM_ZONE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (zone_base == NULL || !esp_ptr_external_ram(zone_base))
        I_Error("PSRAM zone allocation failed");
    return zone_base;
}

void *framebuffer_init(unsigned size)
{
    byte *framebuffer = WiPhoneDoomScreenBuffer();
    if (size != WIPHONE_FPDOOM_FRAMEBUFFER_BYTES || framebuffer == NULL ||
        !esp_ptr_external_ram(framebuffer))
        I_Error("framebuffer allocation failed");
    return framebuffer;
}

int I_GetTime(void)
{
    return (int)(ElapsedUS() * TICRATE / UINT64_C(1000000));
}

void I_Init(void)
{
    I_InitSound();
}

void I_Quit(void)
{
    WiPhoneDoomReportFatal("DOOM_QUIT");
}

void I_WaitVBL(int count)
{
    uint32_t usecs = count > 0 ? (uint32_t)count * 1000000u / 70u : 0;
    if (usecs >= 1000u)
        vTaskDelay(pdMS_TO_TICKS((usecs + 999u) / 1000u));
    else if (usecs != 0)
        ets_delay_us(usecs);
}

void I_BeginRead(void)
{
}

void I_EndRead(void)
{
}

byte *I_AllocLow(int length)
{
    byte *memory;
    if (length <= 0)
        I_Error("invalid low allocation");
    memory = (byte *)heap_caps_malloc((size_t)length, MALLOC_CAP_8BIT);
    if (memory == NULL)
        I_Error("low allocation failed");
    memset(memory, 0, (size_t)length);
    return memory;
}

void I_Tactile(int on, int off, int total)
{
    (void)on;
    (void)off;
    (void)total;
}

ticcmd_t *I_BaseTiccmd(void)
{
    return &emptycmd;
}

void I_Error(char *format, ...)
{
    char message[160];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(message, sizeof(message), format != NULL ? format : "DOOM_FATAL",
              arguments);
    va_end(arguments);
    message[sizeof(message) - 1] = '\0';
    WiPhoneDoomReportFatal(message);
}

void I_SetPalette(byte *palette);

void I_InitGraphics(void)
{
    I_SetPalette(W_CacheLumpName("PLAYPAL", PU_CACHE));
}

void I_ShutdownGraphics(void)
{
}

void I_StartFrame(void)
{
}

boolean I_StartDisplay(void)
{
    const char *error = NULL;
    boolean ready;
    if (display_frame_open)
        I_Error("display frame nested");
    ready = WiPhoneDoomDisplayReady(&error);
    if (error != NULL)
        I_Error("%s", error);
    display_frame_open = ready;
    return ready;
}

void I_StartTic(void)
{
    uint32_t current = WiPhoneDoomReadKeys();
    uint32_t changed = previous_keys ^ current;
    const uint32_t up_mask =
        WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_UP) |
        WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_2);
    const uint32_t left_mask =
        WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_LEFT) |
        WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_4);
    const uint32_t right_mask =
        WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_RIGHT) |
        WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_6);
    const uint32_t down_mask =
        WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_DOWN) |
        WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_5);

    if (pending_keyup != 0)
    {
        PostKey(pending_keyup, false);
        pending_keyup = 0;
    }

    PostHeldKey(previous_keys, current, up_mask, KEY_UPARROW);
    PostHeldKey(previous_keys, current, left_mask, KEY_LEFTARROW);
    PostHeldKey(previous_keys, current, right_mask, KEY_RIGHTARROW);
    PostHeldKey(previous_keys, current, down_mask, KEY_DOWNARROW);
    PostHeldKey(previous_keys, current,
                WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_SELECT), KEY_ENTER);
    PostHeldKey(previous_keys, current,
                WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_BACK), KEY_ESCAPE);
    PostHeldKey(previous_keys, current,
                WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_OK), KEY_RCTRL);
    PostHeldKey(previous_keys, current,
                WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_1), ',');
    PostHeldKey(previous_keys, current,
                WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_3), '.');
    PostHeldKey(previous_keys, current,
                WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_8), ' ');
    PostHeldKey(previous_keys, current,
                WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_ASTERISK), KEY_TAB);

    if ((changed & WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_CALL)) != 0 &&
        KeyHeld(current, WIPHONE_DOOM_KEY_CALL))
    {
        boolean enable = !gamekeydown[KEY_RSHIFT];
        PostKey(KEY_RSHIFT, enable);
        players[consoleplayer].message = enable ? "AUTO RUN ON." : "AUTO RUN OFF.";
    }
    if ((changed & WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_7)) != 0 &&
        KeyHeld(current, WIPHONE_DOOM_KEY_7))
        PostWeaponCycle(0);
    if ((changed & WIPHONE_DOOM_KEY_MASK(WIPHONE_DOOM_KEY_9)) != 0 &&
        KeyHeld(current, WIPHONE_DOOM_KEY_9))
        PostWeaponCycle(1);

    previous_keys = current;
}

void I_UpdateNoBlit(void)
{
}

void I_FinishUpdate(void)
{
    const char *error = NULL;
    if (!display_frame_open)
        I_Error("display frame missing");
    display_frame_open = false;
    if (!palette_valid || screens[0] == NULL ||
        !WiPhoneDoomPresent(screens[0], SCREENWIDTH, display_palette, &error))
        I_Error("%s", error != NULL ? error : "VIDEO_PRESENT");
}

void I_ReadScreen(byte *destination)
{
    if (destination == NULL || screens[0] == NULL)
        I_Error("screen read failed");
    memcpy(destination, screens[0], SCREENWIDTH * SCREENHEIGHT);
}

void I_SetPalette(byte *palette)
{
    byte *gamma = gammatable[usegamma];
    int index;
    if (palette == NULL)
        I_Error("palette missing");

    for (index = 0; index < 256; ++index)
    {
        uint8_t red = gamma[palette[index * 3]];
        uint8_t green = gamma[palette[index * 3 + 1]];
        uint8_t blue = gamma[palette[index * 3 + 2]];
        uint16_t pixel = (uint16_t)(((uint16_t)(red & 0xf8u) << 8) |
                                    ((uint16_t)(green & 0xfcu) << 3) |
                                    ((uint16_t)blue >> 3));
        display_palette[index] = (uint16_t)((pixel << 8) | (pixel >> 8));
    }
    palette_valid = true;
}
