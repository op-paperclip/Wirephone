#include "wiphone_fpdoom_target.h"

#include "wiphone_music.h"

#include <stdlib.h>
#include <string.h>

#include "doomtype.h"
#include "mus2mid.h"
#include "oplplayer.h"

#include "../DoomSfxData.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Standard mus2mid PPQN: the hardcoded tempo meta event pairs with 89 ticks
 * per quarter note to reproduce the 140 Hz MUS tick rate. */
#define WIPHONE_MUS_DIVISION 89

static boolean music_ready;
static const void *current_handle;
static byte *current_midi;

static portMUX_TYPE music_mux = portMUX_INITIALIZER_UNLOCKED;
static char request_name[16];
static int request_looping;
static volatile int request_play;
static volatile int request_stop;
static volatile int desired_volume = 8;
static volatile int desired_paused;
static int applied_volume = -1;
static int applied_paused;
static volatile uint32_t render_peak;

void WiPhoneDoomMusicInit(int sampleRate)
{
    if (music_ready)
        return;
    if (opl_synth_player.init(sampleRate))
        music_ready = true;
}

void WiPhoneDoomMusicRequestPlay(const char *name, int looping)
{
    portENTER_CRITICAL(&music_mux);
    strncpy(request_name, name != NULL ? name : "", sizeof(request_name) - 1);
    request_name[sizeof(request_name) - 1] = '\0';
    request_looping = looping;
    request_play = 1;
    request_stop = 0;
    portEXIT_CRITICAL(&music_mux);
}

void WiPhoneDoomMusicRequestStop(void)
{
    portENTER_CRITICAL(&music_mux);
    request_stop = 1;
    request_play = 0;
    portEXIT_CRITICAL(&music_mux);
}

void WiPhoneDoomMusicSetVolume(int volume)
{
    if (volume < 0)
        volume = 0;
    if (volume > 15)
        volume = 15;
    desired_volume = volume;
}

void WiPhoneDoomMusicSetPaused(int paused)
{
    desired_paused = paused ? 1 : 0;
}

static void StopCurrentSong(void)
{
    if (current_handle != NULL) {
        opl_synth_player.stop();
        opl_synth_player.unregistersong(current_handle);
        current_handle = NULL;
    }
    if (current_midi != NULL) {
        free(current_midi);
        current_midi = NULL;
    }
    applied_paused = 0;
}

static void StartSong(const char *name, int looping)
{
    const uint8_t *mus = NULL;
    uint32_t mus_length = 0;
    byte *midi = NULL;
    size_t midi_length = 0;
    const void *handle;

    StopCurrentSong();

    if (!WiPhoneDoomFindMusic(name, &mus, &mus_length))
        return;
    if (mus2mid(mus, mus_length, &midi, &midi_length, WIPHONE_MUS_DIVISION) != 0 ||
        midi == NULL)
        return;

    handle = opl_synth_player.registersong(midi, (unsigned)midi_length);
    if (handle == NULL) {
        free(midi);
        return;
    }

    current_midi = midi;
    current_handle = handle;
    opl_synth_player.play(handle, looping);
}

void WiPhoneDoomMusicServiceAndRender(int16_t *dest, unsigned frames)
{
    int play;
    int stop;
    int looping;
    int volume;
    int paused;
    char name[16];

    if (!music_ready) {
        memset(dest, 0, (size_t)frames * 2u * sizeof(int16_t));
        return;
    }

    portENTER_CRITICAL(&music_mux);
    stop = request_stop;
    request_stop = 0;
    play = request_play;
    request_play = 0;
    looping = request_looping;
    memcpy(name, request_name, sizeof(name));
    portEXIT_CRITICAL(&music_mux);

    volume = desired_volume;
    paused = desired_paused;

    if (stop)
        StopCurrentSong();
    if (play)
        StartSong(name, looping);

    if (volume != applied_volume) {
        opl_synth_player.setvolume(volume);
        applied_volume = volume;
    }
    if (paused != applied_paused) {
        if (paused)
            opl_synth_player.pause();
        else
            opl_synth_player.resume();
        applied_paused = paused;
    }

    opl_synth_player.render(dest, frames);

    {
        unsigned i;
        uint32_t peak = 0;
        for (i = 0; i < frames * 2u; ++i) {
            int value = dest[i];
            if (value < 0)
                value = -value;
            if ((uint32_t)value > peak)
                peak = (uint32_t)value;
        }
        if (peak > render_peak)
            render_peak = peak;
    }
}

void WiPhoneDoomMusicDiag(int *ready, int *songActive, uint32_t *renderPeak)
{
    if (ready != NULL)
        *ready = music_ready ? 1 : 0;
    if (songActive != NULL)
        *songActive = current_handle != NULL ? 1 : 0;
    if (renderPeak != NULL) {
        *renderPeak = render_peak;
        render_peak = 0;
    }
}
