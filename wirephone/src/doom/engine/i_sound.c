#include "wiphone_fpdoom_target.h"
// Emacs style mode select   -*- C++ -*- 
//-----------------------------------------------------------------------------
//
// $Id:$
//
// Copyright (C) 1993-1996 by id Software, Inc.
//
// This source is available for distribution and/or modification
// only under the terms of the DOOM Source Code License as
// published by id Software. All rights reserved.
//
// The source is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// FITNESS FOR A PARTICULAR PURPOSE. See the DOOM Source Code License
// for more details.
//
// $Log:$
//
// DESCRIPTION:
//	System interface for sound.
//
//-----------------------------------------------------------------------------

static const char
rcsid[] = "$Id: i_unix.c,v 1.5 1997/02/03 22:45:10 b1 Exp $";

#include <stdio.h>
#include <stdlib.h>
#if defined(WIPHONE_ESP32_TARGET) && !defined(WIPHONE_HEADLESS_BENCHMARK)
// Include the Doom engine headers first: doomtype.h defines
//   typedef enum {false, true} boolean;
// in C mode, which breaks if <stdbool.h> (pulled in by DoomPlatform.h and the
// FreeRTOS headers below) turns false/true into macros beforehand.
#include "i_system.h"
#include "i_sound.h"
#include "sounds.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "../DoomPlatform.h"
#include "../DoomSfxData.h"
#include "wiphone_music.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define WIPHONE_SOUND_FRAMES 256
#define WIPHONE_SOUND_CHANNELS 8
#define WIPHONE_SOUND_RATE 11025
#define WIPHONE_SOUND_TASK_STACK 4096
#define WIPHONE_SOUND_TASK_PRIORITY 9
#define WIPHONE_SOUND_WRITE_TIMEOUT_MS 100
#define WIPHONE_SOUND_STOP_TIMEOUT_MS 750

typedef struct {
    const unsigned char *samples;
    uint32_t sample_count;
    uint32_t source_rate;
    uint32_t position;
    uint32_t step;
    uint32_t started_at;
    int handle;
    int sfx_id;
    int left_volume;
    int right_volume;
} wiphone_sound_channel_t;

static wiphone_sound_channel_t sound_channels[WIPHONE_SOUND_CHANNELS];
static signed short mixbuffer[WIPHONE_SOUND_FRAMES * 2];
static signed short musicbuffer[WIPHONE_SOUND_FRAMES * 2];
static const unsigned char *sfx_samples[NUMSFX];
static uint32_t sfx_sample_counts[NUMSFX];
static uint32_t sfx_sample_rates[NUMSFX];
static uint32_t steptable[256];
static uint32_t next_handle = 1;
static uint32_t start_sequence;
static TaskHandle_t sound_task;
static SemaphoreHandle_t sound_task_stopped;
static volatile boolean sound_task_stop;
static boolean sound_initialized;
static boolean sound_output_active;
static volatile uint32_t sound_mixed_blocks;
static volatile uint32_t sound_submitted_blocks;
static volatile uint32_t sound_write_failures;
// A FreeRTOS mutex (not a portMUX spinlock): the mix holds it for the whole
// ~256-frame block, so a spinlock would keep interrupts disabled far too long.
// Every caller is task context, and priority inheritance avoids inversion
// between the engine task and the mixer task.
static SemaphoreHandle_t sound_mutex;

static void SoundLock(void)
{
    if (sound_mutex != NULL)
        xSemaphoreTake(sound_mutex, portMAX_DELAY);
}

static void SoundUnlock(void)
{
    if (sound_mutex != NULL)
        xSemaphoreGive(sound_mutex);
}

static int ClampVolume(int volume)
{
    if (volume < 0)
        return 0;
    if (volume > 127)
        return 127;
    return volume;
}

static int ClampSeparation(int separation)
{
    if (separation < 0)
        return 0;
    if (separation > 255)
        return 255;
    return separation;
}

static int ClampPitch(int pitch)
{
    if (pitch < 0)
        return 0;
    if (pitch > 255)
        return 255;
    return pitch;
}

static void SetChannelParams(wiphone_sound_channel_t *channel,
                             int volume, int separation, int pitch)
{
    int left_volume;
    int right_volume;

    volume = ClampVolume(volume);
    separation = ClampSeparation(separation) + 1;
    left_volume = volume - ((volume * separation * separation) >> 16);
    separation -= 257;
    right_volume = volume - ((volume * separation * separation) >> 16);

    channel->left_volume = ClampVolume(left_volume);
    channel->right_volume = ClampVolume(right_volume);
    pitch = ClampPitch(pitch);
    channel->step = (uint32_t)(((uint64_t)steptable[pitch] *
                                channel->source_rate +
                                WIPHONE_SOUND_RATE / 2) /
                               WIPHONE_SOUND_RATE);
    if (channel->step == 0)
        channel->step = 1;
}

static void ClearChannelsLocked(void)
{
    int i;
    for (i = 0; i < WIPHONE_SOUND_CHANNELS; ++i)
        sound_channels[i].samples = NULL;
}

static boolean HandleIsPlayingLocked(int handle)
{
    int i;
    for (i = 0; i < WIPHONE_SOUND_CHANNELS; ++i)
        if (sound_channels[i].samples != NULL &&
            sound_channels[i].handle == handle)
            return true;
    return false;
}

static int AddSfx(int sfx_id, int volume, int separation, int pitch)
{
    int i;
    int slot = -1;
    uint32_t oldest = UINT32_MAX;

    if (sfx_id <= 0 || sfx_id >= NUMSFX ||
        sfx_samples[sfx_id] == NULL || sfx_sample_counts[sfx_id] == 0)
        return -1;

    SoundLock();
    if (!sound_output_active) {
        SoundUnlock();
        return -1;
    }

    if (sfx_id == sfx_sawup || sfx_id == sfx_sawidl ||
        sfx_id == sfx_sawful || sfx_id == sfx_sawhit ||
        sfx_id == sfx_stnmov || sfx_id == sfx_pistol) {
        for (i = 0; i < WIPHONE_SOUND_CHANNELS; ++i) {
            if (sound_channels[i].samples != NULL &&
                sound_channels[i].sfx_id == sfx_id) {
                sound_channels[i].samples = NULL;
                slot = i;
                break;
            }
        }
    }

    if (slot < 0) {
        for (i = 0; i < WIPHONE_SOUND_CHANNELS; ++i) {
            if (sound_channels[i].samples == NULL) {
                slot = i;
                break;
            }
            if (sound_channels[i].started_at < oldest) {
                oldest = sound_channels[i].started_at;
                slot = i;
            }
        }
    }

    if (slot < 0)
        slot = 0;

    sound_channels[slot].samples = sfx_samples[sfx_id];
    sound_channels[slot].sample_count = sfx_sample_counts[sfx_id];
    sound_channels[slot].source_rate = sfx_sample_rates[sfx_id];
    sound_channels[slot].position = 0;
    sound_channels[slot].started_at = ++start_sequence;
    sound_channels[slot].sfx_id = sfx_id;
    if (next_handle == 0 || next_handle > INT32_MAX)
        next_handle = 1;
    sound_channels[slot].handle = (int)next_handle++;
    SetChannelParams(&sound_channels[slot], volume, separation, pitch);
    i = sound_channels[slot].handle;
    SoundUnlock();
    return i;
}

static void MixSoundBlock(void)
{
    int frame;

    SoundLock();
    for (frame = 0; frame < WIPHONE_SOUND_FRAMES; ++frame) {
        int channel_index;
        int left = 0;
        int right = 0;

        for (channel_index = 0;
             channel_index < WIPHONE_SOUND_CHANNELS;
             ++channel_index) {
            wiphone_sound_channel_t *channel =
                &sound_channels[channel_index];
            uint32_t sample_index;
            int sample;

            if (channel->samples == NULL)
                continue;
            sample_index = channel->position >> 16;
            if (sample_index >= channel->sample_count) {
                channel->samples = NULL;
                continue;
            }

            sample = (int)channel->samples[sample_index] - 128;
            left += (channel->left_volume * sample * 256) / 127;
            right += (channel->right_volume * sample * 256) / 127;
            channel->position += channel->step;
            if ((channel->position >> 16) >= channel->sample_count)
                channel->samples = NULL;
        }

        if (left > INT16_MAX)
            left = INT16_MAX;
        else if (left < INT16_MIN)
            left = INT16_MIN;
        if (right > INT16_MAX)
            right = INT16_MAX;
        else if (right < INT16_MIN)
            right = INT16_MIN;
        mixbuffer[frame * 2] = (signed short)left;
        mixbuffer[frame * 2 + 1] = (signed short)right;
    }
    SoundUnlock();
}

static void SoundTask(void *argument)
{
    (void)argument;
    while (!sound_task_stop) {
        int i;
        MixSoundBlock();
        WiPhoneDoomMusicServiceAndRender(musicbuffer, WIPHONE_SOUND_FRAMES);
        for (i = 0; i < WIPHONE_SOUND_FRAMES * 2; ++i) {
            int mixed = mixbuffer[i] + musicbuffer[i];
            if (mixed > INT16_MAX)
                mixed = INT16_MAX;
            else if (mixed < INT16_MIN)
                mixed = INT16_MIN;
            mixbuffer[i] = (signed short)mixed;
        }
        ++sound_mixed_blocks;
        if (WiPhoneDoomAudioWrite(mixbuffer, WIPHONE_SOUND_FRAMES,
                                  WIPHONE_SOUND_WRITE_TIMEOUT_MS)) {
            ++sound_submitted_blocks;
        } else {
            ++sound_write_failures;
            vTaskDelay(1);
        }
    }

    SoundLock();
    sound_task = NULL;
    sound_output_active = false;
    SoundUnlock();
    if (sound_task_stopped != NULL)
        xSemaphoreGive(sound_task_stopped);
    vTaskDelete(NULL);
}

// The codec/I2S lease is owned by DoomApp on the GUI task (see
// WiPhoneDoomAudioStart/Stop). This mixer task only produces PCM and calls the
// thread-safe WiPhoneDoomAudioWrite (i2s_write); it never touches the codec/I2C
// bus, so it cannot race the keypad or other I2C peripherals.
static boolean StartSoundOutput(void)
{
    TaskHandle_t task = NULL;

    if (!sound_initialized || sound_task_stopped == NULL ||
        WiPhoneDoomSfxCount() == 0)
        return false;

    SoundLock();
    if (sound_task != NULL || sound_output_active) {
        SoundUnlock();
        return true;
    }
    sound_task_stop = false;
    SoundUnlock();

    if (sound_task_stopped != NULL)
        xSemaphoreTake(sound_task_stopped, 0);
    if (xTaskCreatePinnedToCore(SoundTask, "doom-sfx",
                                WIPHONE_SOUND_TASK_STACK, NULL,
                                WIPHONE_SOUND_TASK_PRIORITY, &task, 0) != pdPASS) {
        return false;
    }

    SoundLock();
    sound_task = task;
    sound_output_active = true;
    SoundUnlock();
    return true;
}

void I_PauseSoundOutput(void)
{
    TaskHandle_t task;

    SoundLock();
    sound_task_stop = true;
    task = sound_task;
    SoundUnlock();

    if (task != NULL &&
        (sound_task_stopped == NULL ||
         xSemaphoreTake(sound_task_stopped,
                        pdMS_TO_TICKS(WIPHONE_SOUND_STOP_TIMEOUT_MS)) != pdTRUE)) {
        SoundLock();
        task = sound_task;
        sound_task = NULL;
        sound_output_active = false;
        SoundUnlock();
        if (task != NULL)
            vTaskDelete(task);
    }

    SoundLock();
    ClearChannelsLocked();
    sound_output_active = false;
    SoundUnlock();
}

void I_ResumeSoundOutput(void)
{
    StartSoundOutput();
}

void I_SetChannels(void)
{
    int i;
    for (i = 0; i < 256; ++i)
        steptable[i] = (uint32_t)(pow(2.0, ((double)i - 128.0) / 64.0) *
                                  65536.0);
}

void I_SetSfxVolume(int volume)
{
    snd_SfxVolume = volume;
}

void I_SetMusicVolume(int volume)
{
    snd_MusicVolume = volume;
    WiPhoneDoomMusicSetVolume(volume);
}

int I_GetSfxLumpNum(sfxinfo_t *sfx)
{
    (void)sfx;
    return 0;
}

int I_StartSound(int id, int volume, int separation, int pitch, int priority)
{
    (void)priority;
    return AddSfx(id, volume, separation, pitch);
}

void I_StopSound(int handle)
{
    int i;
    SoundLock();
    for (i = 0; i < WIPHONE_SOUND_CHANNELS; ++i) {
        if (sound_channels[i].samples != NULL &&
            sound_channels[i].handle == handle) {
            sound_channels[i].samples = NULL;
            break;
        }
    }
    SoundUnlock();
}

int I_SoundIsPlaying(int handle)
{
    boolean playing;
    if (handle <= 0)
        return 0;
    SoundLock();
    playing = HandleIsPlayingLocked(handle);
    SoundUnlock();
    return playing;
}

void I_UpdateSound(void)
{
}

void I_SubmitSound(void)
{
}

void I_UpdateSoundParams(int handle, int volume, int separation, int pitch)
{
    int i;
    SoundLock();
    for (i = 0; i < WIPHONE_SOUND_CHANNELS; ++i) {
        if (sound_channels[i].samples != NULL &&
            sound_channels[i].handle == handle) {
            SetChannelParams(&sound_channels[i], volume, separation, pitch);
            break;
        }
    }
    SoundUnlock();
}

void I_ShutdownSound(void)
{
    I_PauseSoundOutput();
    sound_initialized = false;
    if (sound_task_stopped != NULL) {
        vSemaphoreDelete(sound_task_stopped);
        sound_task_stopped = NULL;
    }
}

void I_InitSound(void)
{
    const unsigned char *fallback_samples = NULL;
    uint32_t fallback_count = 0;
    uint32_t fallback_rate = 0;
    int i;

    if (sound_initialized) {
        I_ResumeSoundOutput();
        return;
    }

    if (sound_mutex == NULL)
        sound_mutex = xSemaphoreCreateMutex();
    sound_mixed_blocks = 0;
    sound_submitted_blocks = 0;
    sound_write_failures = 0;
    memset(sound_channels, 0, sizeof(sound_channels));
    memset(mixbuffer, 0, sizeof(mixbuffer));
    memset(sfx_samples, 0, sizeof(sfx_samples));
    memset(sfx_sample_counts, 0, sizeof(sfx_sample_counts));
    memset(sfx_sample_rates, 0, sizeof(sfx_sample_rates));
    I_SetChannels();
    WiPhoneDoomFindSfx("pistol", &fallback_samples,
                       &fallback_count, &fallback_rate);

    for (i = 1; i < NUMSFX; ++i) {
        const unsigned char *samples = NULL;
        uint32_t sample_count = 0;
        uint32_t sample_rate = 0;
        if (S_sfx[i].link != NULL) {
            int linked = (int)(S_sfx[i].link - S_sfx);
            if (linked > 0 && linked < i) {
                samples = sfx_samples[linked];
                sample_count = sfx_sample_counts[linked];
                sample_rate = sfx_sample_rates[linked];
            }
        } else {
            WiPhoneDoomFindSfx(S_sfx[i].name, &samples,
                               &sample_count, &sample_rate);
        }
        if (samples == NULL) {
            samples = fallback_samples;
            sample_count = fallback_count;
            sample_rate = fallback_rate;
        }
        sfx_samples[i] = samples;
        sfx_sample_counts[i] = sample_count;
        sfx_sample_rates[i] = sample_rate;
        S_sfx[i].data = (void *)samples;
    }

    WiPhoneDoomMusicInit(WIPHONE_SOUND_RATE);
    sound_task_stopped = xSemaphoreCreateBinary();
    sound_initialized = true;
    StartSoundOutput();
}

void WiPhoneDoomAudioTelemetry(uint32_t* mixedBlocks, uint32_t* submittedBlocks,
                               uint32_t* writeFailures, uint32_t* activeChannels,
                               int* running)
{
    uint32_t channels = 0;
    int i;

    SoundLock();
    for (i = 0; i < WIPHONE_SOUND_CHANNELS; ++i) {
        if (sound_channels[i].samples != NULL)
            ++channels;
    }
    if (running != NULL)
        *running = sound_output_active ? 1 : 0;
    SoundUnlock();

    if (mixedBlocks != NULL)
        *mixedBlocks = sound_mixed_blocks;
    if (submittedBlocks != NULL)
        *submittedBlocks = sound_submitted_blocks;
    if (writeFailures != NULL)
        *writeFailures = sound_write_failures;
    if (activeChannels != NULL)
        *activeChannels = channels;
}

void I_InitMusic(void) { }
void I_ShutdownMusic(void) { }
void I_PlaySong(int handle, int looping) { (void)handle; (void)looping; }
void I_PauseSong(int handle) { (void)handle; WiPhoneDoomMusicSetPaused(1); }
void I_ResumeSong(int handle) { (void)handle; WiPhoneDoomMusicSetPaused(0); }
void I_StopSong(int handle) { (void)handle; }
void I_UnRegisterSong(int handle) { (void)handle; }
int I_RegisterSong(void *data) { (void)data; return 1; }
int I_QrySongPlaying(int handle) { (void)handle; return 0; }
void I_HandleSoundTimer(int ignore) { (void)ignore; }
int I_SoundSetTimer(int duration_of_tick) { (void)duration_of_tick; return 0; }
void I_SoundDelTimer(void) { }
#elif 1
#include "z_zone.h"

#include "i_system.h"
#include "i_sound.h"
#include "m_argv.h"
#include "m_misc.h"
#include "w_wad.h"

#include "doomdef.h"

void I_SetChannels() { }
void I_SetSfxVolume(int volume) { }
void I_SetMusicVolume(int volume) { }

int I_GetSfxLumpNum(sfxinfo_t* sfx) {
    char namebuf[9];
    sprintf(namebuf, "ds%s", sfx->name);
    return W_GetNumForName(namebuf);
}

int I_StartSound(int id, int vol, int sep, int pitch, int priority) { return id; }
void I_StopSound (int handle) { }
int I_SoundIsPlaying(int handle) { return 0; }
void I_UpdateSound(void) { }
void I_SubmitSound(void) { }
void I_UpdateSoundParams(int handle, int vol, int sep, int pitch) { }
void I_ShutdownSound(void) { }
void I_InitSound() { }
void I_PauseSoundOutput(void) { }
void I_ResumeSoundOutput(void) { }
void I_InitMusic(void) { }
void I_ShutdownMusic(void) { }
void I_PlaySong(int handle, int looping) { }
void I_PauseSong (int handle) { }
void I_ResumeSong (int handle) { }
void I_StopSong(int handle) { }
void I_UnRegisterSong(int handle) { }
int I_RegisterSong(void* data) { return 1; }
int I_QrySongPlaying(int handle) { return 0; }
void I_HandleSoundTimer(int ignore ) { }
int I_SoundSetTimer(int duration_of_tick ) { return 0; }
void I_SoundDelTimer() { }
#else
#include <stdarg.h>

#include <math.h>

#include <sys/time.h>
#include <sys/types.h>

#ifndef LINUX
#include <sys/filio.h>
#endif

#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>

// Linux voxware output.
#include <linux/soundcard.h>

// Timer stuff. Experimental.
#include <time.h>
#include <signal.h>

#include "z_zone.h"

#include "i_system.h"
#include "i_sound.h"
#include "m_argv.h"
#include "m_misc.h"
#include "w_wad.h"

#include "doomdef.h"

// UNIX hack, to be removed.
#ifdef SNDSERV
// Separate sound server process.
FILE*	sndserver=0;
char*	sndserver_filename = "./sndserver ";
#elif SNDINTR

// Update all 30 millisecs, approx. 30fps synchronized.
// Linux resolution is allegedly 10 millisecs,
//  scale is microseconds.
#define SOUND_INTERVAL     500

// Get the interrupt. Set duration in millisecs.
int I_SoundSetTimer( int duration_of_tick );
void I_SoundDelTimer( void );
#else
// None?
#endif


// A quick hack to establish a protocol between
// synchronous mix buffer updates and asynchronous
// audio writes. Probably redundant with gametic.
static int flag = 0;

// The number of internal mixing channels,
//  the samples calculated for each mixing step,
//  the size of the 16bit, 2 hardware channel (stereo)
//  mixing buffer, and the samplerate of the raw data.


// Needed for calling the actual sound output.
#define SAMPLECOUNT		512
#define NUM_CHANNELS		8
// It is 2 for 16bit, and 2 for two channels.
#define BUFMUL                  4
#define MIXBUFFERSIZE		(SAMPLECOUNT*BUFMUL)

#define SAMPLERATE		11025	// Hz
#define SAMPLESIZE		2   	// 16bit

// The actual lengths of all sound effects.
int 		lengths[NUMSFX];

// The actual output device.
int	audio_fd;

// The global mixing buffer.
// Basically, samples from all active internal channels
//  are modifed and added, and stored in the buffer
//  that is submitted to the audio device.
signed short	mixbuffer[MIXBUFFERSIZE];


// The channel step amount...
unsigned int	channelstep[NUM_CHANNELS];
// ... and a 0.16 bit remainder of last step.
unsigned int	channelstepremainder[NUM_CHANNELS];


// The channel data pointers, start and end.
unsigned char*	channels[NUM_CHANNELS];
unsigned char*	channelsend[NUM_CHANNELS];


// Time/gametic that the channel started playing,
//  used to determine oldest, which automatically
//  has lowest priority.
// In case number of active sounds exceeds
//  available channels.
int		channelstart[NUM_CHANNELS];

// The sound in channel handles,
//  determined on registration,
//  might be used to unregister/stop/modify,
//  currently unused.
int 		channelhandles[NUM_CHANNELS];

// SFX id of the playing sound effect.
// Used to catch duplicates (like chainsaw).
int		channelids[NUM_CHANNELS];			

// Pitch to stepping lookup, unused.
int		steptable[256];

// Volume lookups.
int		vol_lookup[128*256];

// Hardware left and right channel volume lookup.
int*		channelleftvol_lookup[NUM_CHANNELS];
int*		channelrightvol_lookup[NUM_CHANNELS];




//
// Safe ioctl, convenience.
//
void
myioctl
( int	fd,
  int	command,
  int*	arg )
{   
    int		rc;
    extern int	errno;
    
    rc = ioctl(fd, command, arg);  
    if (rc < 0)
    {
	fprintf(stderr, "ioctl(dsp,%d,arg) failed\n", command);
	fprintf(stderr, "errno=%d\n", errno);
	exit(-1);
    }
}





//
// This function loads the sound data from the WAD lump,
//  for single sound.
//
void*
getsfx
( char*         sfxname,
  int*          len )
{
    unsigned char*      sfx;
    unsigned char*      paddedsfx;
    int                 i;
    int                 size;
    int                 paddedsize;
    char                name[20];
    int                 sfxlump;

    
    // Get the sound data from the WAD, allocate lump
    //  in zone memory.
    sprintf(name, "ds%s", sfxname);

    // Now, there is a severe problem with the
    //  sound handling, in it is not (yet/anymore)
    //  gamemode aware. That means, sounds from
    //  DOOM II will be requested even with DOOM
    //  shareware.
    // The sound list is wired into sounds.c,
    //  which sets the external variable.
    // I do not do runtime patches to that
    //  variable. Instead, we will use a
    //  default sound for replacement.
    if ( W_CheckNumForName(name) == -1 )
      sfxlump = W_GetNumForName("dspistol");
    else
      sfxlump = W_GetNumForName(name);
    
    size = W_LumpLength( sfxlump );

    // Debug.
    // fprintf( stderr, "." );
    //fprintf( stderr, " -loading  %s (lump %d, %d bytes)\n",
    //	     sfxname, sfxlump, size );
    //fflush( stderr );
    
    sfx = (unsigned char*)W_CacheLumpNum( sfxlump, PU_STATIC );

    // Pads the sound effect out to the mixing buffer size.
    // The original realloc would interfere with zone memory.
    paddedsize = ((size-8 + (SAMPLECOUNT-1)) / SAMPLECOUNT) * SAMPLECOUNT;

    // Allocate from zone memory.
    paddedsfx = (unsigned char*)Z_Malloc( paddedsize+8, PU_STATIC, 0 );
    // ddt: (unsigned char *) realloc(sfx, paddedsize+8);
    // This should interfere with zone memory handling,
    //  which does not kick in in the soundserver.

    // Now copy and pad.
    memcpy(  paddedsfx, sfx, size );
    for (i=size ; i<paddedsize+8 ; i++)
        paddedsfx[i] = 128;

    // Remove the cached lump.
    Z_Free( sfx );
    
    // Preserve padded length.
    *len = paddedsize;

    // Return allocated padded data.
    return (void *) (paddedsfx + 8);
}





//
// This function adds a sound to the
//  list of currently active sounds,
//  which is maintained as a given number
//  (eight, usually) of internal channels.
// Returns a handle.
//
int
addsfx
( int		sfxid,
  int		volume,
  int		step,
  int		seperation )
{
    static unsigned short	handlenums = 0;
 
    int		i;
    int		rc = -1;
    
    int		oldest = gametic;
    int		oldestnum = 0;
    int		slot;

    int		rightvol;
    int		leftvol;

    // Chainsaw troubles.
    // Play these sound effects only one at a time.
    if ( sfxid == sfx_sawup
	 || sfxid == sfx_sawidl
	 || sfxid == sfx_sawful
	 || sfxid == sfx_sawhit
	 || sfxid == sfx_stnmov
	 || sfxid == sfx_pistol	 )
    {
	// Loop all channels, check.
	for (i=0 ; i<NUM_CHANNELS ; i++)
	{
	    // Active, and using the same SFX?
	    if ( (channels[i])
		 && (channelids[i] == sfxid) )
	    {
		// Reset.
		channels[i] = 0;
		// We are sure that iff,
		//  there will only be one.
		break;
	    }
	}
    }

    // Loop all channels to find oldest SFX.
    for (i=0; (i<NUM_CHANNELS) && (channels[i]); i++)
    {
	if (channelstart[i] < oldest)
	{
	    oldestnum = i;
	    oldest = channelstart[i];
	}
    }

    // Tales from the cryptic.
    // If we found a channel, fine.
    // If not, we simply overwrite the first one, 0.
    // Probably only happens at startup.
    if (i == NUM_CHANNELS)
	slot = oldestnum;
    else
	slot = i;

    // Okay, in the less recent channel,
    //  we will handle the new SFX.
    // Set pointer to raw data.
    channels[slot] = (unsigned char *) S_sfx[sfxid].data;
    // Set pointer to end of raw data.
    channelsend[slot] = channels[slot] + lengths[sfxid];

    // Reset current handle number, limited to 0..100.
    if (!handlenums)
	handlenums = 100;

    // Assign current handle number.
    // Preserved so sounds could be stopped (unused).
    channelhandles[slot] = rc = handlenums++;

    // Set stepping???
    // Kinda getting the impression this is never used.
    channelstep[slot] = step;
    // ???
    channelstepremainder[slot] = 0;
    // Should be gametic, I presume.
    channelstart[slot] = gametic;

    // Separation, that is, orientation/stereo.
    //  range is: 1 - 256
    seperation += 1;

    // Per left/right channel.
    //  x^2 seperation,
    //  adjust volume properly.
    leftvol =
	volume - ((volume*seperation*seperation) >> 16); ///(256*256);
    seperation = seperation - 257;
    rightvol =
	volume - ((volume*seperation*seperation) >> 16);	

    // Sanity check, clamp volume.
    if (rightvol < 0 || rightvol > 127)
	I_Error("rightvol out of bounds");
    
    if (leftvol < 0 || leftvol > 127)
	I_Error("leftvol out of bounds");
    
    // Get the proper lookup table piece
    //  for this volume level???
    channelleftvol_lookup[slot] = &vol_lookup[leftvol*256];
    channelrightvol_lookup[slot] = &vol_lookup[rightvol*256];

    // Preserve sound SFX id,
    //  e.g. for avoiding duplicates of chainsaw.
    channelids[slot] = sfxid;

    // You tell me.
    return rc;
}





//
// SFX API
// Note: this was called by S_Init.
// However, whatever they did in the
// old DPMS based DOS version, this
// were simply dummies in the Linux
// version.
// See soundserver initdata().
//
void I_SetChannels()
{
  // Init internal lookups (raw data, mixing buffer, channels).
  // This function sets up internal lookups used during
  //  the mixing process. 
  int		i;
  int		j;
    
  int*	steptablemid = steptable + 128;
  
  // Okay, reset internal mixing channels to zero.
  /*for (i=0; i<NUM_CHANNELS; i++)
  {
    channels[i] = 0;
  }*/

  // This table provides step widths for pitch parameters.
  // I fail to see that this is currently used.
  for (i=-128 ; i<128 ; i++)
    steptablemid[i] = (int)(pow(2.0, (i/64.0))*65536.0);
  
  
  // Generates volume lookup tables
  //  which also turn the unsigned samples
  //  into signed samples.
  for (i=0 ; i<128 ; i++)
    for (j=0 ; j<256 ; j++)
      vol_lookup[i*256+j] = (i*(j-128)*256)/127;
}	

 
void I_SetSfxVolume(int volume)
{
  // Identical to DOS.
  // Basically, this should propagate
  //  the menu/config file setting
  //  to the state variable used in
  //  the mixing.
  snd_SfxVolume = volume;
}

// MUSIC API - dummy. Some code from DOS version.
void I_SetMusicVolume(int volume)
{
  // Internal state variable.
  snd_MusicVolume = volume;
  // Now set volume on output device.
  // Whatever( snd_MusciVolume );
}


//
// Retrieve the raw data lump index
//  for a given SFX name.
//
int I_GetSfxLumpNum(sfxinfo_t* sfx)
{
    char namebuf[9];
    sprintf(namebuf, "ds%s", sfx->name);
    return W_GetNumForName(namebuf);
}

//
// Starting a sound means adding it
//  to the current list of active sounds
//  in the internal channels.
// As the SFX info struct contains
//  e.g. a pointer to the raw data,
//  it is ignored.
// As our sound handling does not handle
//  priority, it is ignored.
// Pitching (that is, increased speed of playback)
//  is set, but currently not used by mixing.
//
int
I_StartSound
( int		id,
  int		vol,
  int		sep,
  int		pitch,
  int		priority )
{

  // UNUSED
  priority = 0;
  
#ifdef SNDSERV 
    if (sndserver)
    {
	fprintf(sndserver, "p%2.2x%2.2x%2.2x%2.2x\n", id, pitch, vol, sep);
	fflush(sndserver);
    }
    // warning: control reaches end of non-void function.
    return id;
#else
    // Debug.
    //fprintf( stderr, "starting sound %d", id );
    
    // Returns a handle (not used).
    id = addsfx( id, vol, steptable[pitch], sep );

    // fprintf( stderr, "/handle is %d\n", id );
    
    return id;
#endif
}



void I_StopSound (int handle)
{
  // You need the handle returned by StartSound.
  // Would be looping all channels,
  //  tracking down the handle,
  //  an setting the channel to zero.
  
  // UNUSED.
  handle = 0;
}


int I_SoundIsPlaying(int handle)
{
    // Ouch.
    return gametic < handle;
}




//
// This function loops all active (internal) sound
//  channels, retrieves a given number of samples
//  from the raw sound data, modifies it according
//  to the current (internal) channel parameters,
//  mixes the per channel samples into the global
//  mixbuffer, clamping it to the allowed range,
//  and sets up everything for transferring the
//  contents of the mixbuffer to the (two)
//  hardware channels (left and right, that is).
//
// This function currently supports only 16bit.
//
void I_UpdateSound( void )
{
#ifdef SNDINTR
  // Debug. Count buffer misses with interrupt.
  static int misses = 0;
#endif

  
  // Mix current sound data.
  // Data, from raw sound, for right and left.
  register unsigned int	sample;
  register int		dl;
  register int		dr;
  
  // Pointers in global mixbuffer, left, right, end.
  signed short*		leftout;
  signed short*		rightout;
  signed short*		leftend;
  // Step in mixbuffer, left and right, thus two.
  int				step;

  // Mixing channel index.
  int				chan;
    
    // Left and right channel
    //  are in global mixbuffer, alternating.
    leftout = mixbuffer;
    rightout = mixbuffer+1;
    step = 2;

    // Determine end, for left channel only
    //  (right channel is implicit).
    leftend = mixbuffer + SAMPLECOUNT*step;

    // Mix sounds into the mixing buffer.
    // Loop over step*SAMPLECOUNT,
    //  that is 512 values for two channels.
    while (leftout != leftend)
    {
	// Reset left/right value. 
	dl = 0;
	dr = 0;

	// Love thy L2 chache - made this a loop.
	// Now more channels could be set at compile time
	//  as well. Thus loop those  channels.
	for ( chan = 0; chan < NUM_CHANNELS; chan++ )
	{
	    // Check channel, if active.
	    if (channels[ chan ])
	    {
		// Get the raw data from the channel. 
		sample = *channels[ chan ];
		// Add left and right part
		//  for this channel (sound)
		//  to the current data.
		// Adjust volume accordingly.
		dl += channelleftvol_lookup[ chan ][sample];
		dr += channelrightvol_lookup[ chan ][sample];
		// Increment index ???
		channelstepremainder[ chan ] += channelstep[ chan ];
		// MSB is next sample???
		channels[ chan ] += channelstepremainder[ chan ] >> 16;
		// Limit to LSB???
		channelstepremainder[ chan ] &= 65536-1;

		// Check whether we are done.
		if (channels[ chan ] >= channelsend[ chan ])
		    channels[ chan ] = 0;
	    }
	}
	
	// Clamp to range. Left hardware channel.
	// Has been char instead of short.
	// if (dl > 127) *leftout = 127;
	// else if (dl < -128) *leftout = -128;
	// else *leftout = dl;

	if (dl > 0x7fff)
	    *leftout = 0x7fff;
	else if (dl < -0x8000)
	    *leftout = -0x8000;
	else
	    *leftout = dl;

	// Same for right hardware channel.
	if (dr > 0x7fff)
	    *rightout = 0x7fff;
	else if (dr < -0x8000)
	    *rightout = -0x8000;
	else
	    *rightout = dr;

	// Increment current pointers in mixbuffer.
	leftout += step;
	rightout += step;
    }

#ifdef SNDINTR
    // Debug check.
    if ( flag )
    {
      misses += flag;
      flag = 0;
    }
    
    if ( misses > 10 )
    {
      fprintf( stderr, "I_SoundUpdate: missed 10 buffer writes\n");
      misses = 0;
    }
    
    // Increment flag for update.
    flag++;
#endif
}


// 
// This would be used to write out the mixbuffer
//  during each game loop update.
// Updates sound buffer and audio device at runtime. 
// It is called during Timer interrupt with SNDINTR.
// Mixing now done synchronous, and
//  only output be done asynchronous?
//
void
I_SubmitSound(void)
{
  // Write it to DSP device.
  write(audio_fd, mixbuffer, SAMPLECOUNT*BUFMUL);
}



void
I_UpdateSoundParams
( int	handle,
  int	vol,
  int	sep,
  int	pitch)
{
  // I fail too see that this is used.
  // Would be using the handle to identify
  //  on which channel the sound might be active,
  //  and resetting the channel parameters.

  // UNUSED.
  handle = vol = sep = pitch = 0;
}




void I_ShutdownSound(void)
{    
#ifdef SNDSERV
  if (sndserver)
  {
    // Send a "quit" command.
    fprintf(sndserver, "q\n");
    fflush(sndserver);
  }
#else
  // Wait till all pending sounds are finished.
  int done = 0;
  int i;
  

  // FIXME (below).
  fprintf( stderr, "I_ShutdownSound: NOT finishing pending sounds\n");
  fflush( stderr );
  
  while ( !done )
  {
    for( i=0 ; i<8 && !channels[i] ; i++);
    
    // FIXME. No proper channel output.
    //if (i==8)
    done=1;
  }
#ifdef SNDINTR
  I_SoundDelTimer();
#endif
  
  // Cleaning up -releasing the DSP device.
  close ( audio_fd );
#endif

  // Done.
  return;
}






void
I_InitSound()
{ 
#ifdef SNDSERV
  char buffer[256];
  
  if (getenv("DOOMWADDIR"))
    sprintf(buffer, "%s/%s",
	    getenv("DOOMWADDIR"),
	    sndserver_filename);
  else
    sprintf(buffer, "%s", sndserver_filename);
  
  // start sound process
  if ( !access(buffer, X_OK) )
  {
    strcat(buffer, " -quiet");
    sndserver = popen(buffer, "w");
  }
  else
    fprintf(stderr, "Could not start sound server [%s]\n", buffer);
#else
    
  int i;
  
#ifdef SNDINTR
  fprintf( stderr, "I_SoundSetTimer: %d microsecs\n", SOUND_INTERVAL );
  I_SoundSetTimer( SOUND_INTERVAL );
#endif
    
  // Secure and configure sound device first.
  fprintf( stderr, "I_InitSound: ");
  
  audio_fd = open("/dev/dsp", O_WRONLY);
  if (audio_fd<0)
    fprintf(stderr, "Could not open /dev/dsp\n");
  
                     
  i = 11 | (2<<16);                                           
  myioctl(audio_fd, SNDCTL_DSP_SETFRAGMENT, &i);
  myioctl(audio_fd, SNDCTL_DSP_RESET, 0);
  
  i=SAMPLERATE;
  
  myioctl(audio_fd, SNDCTL_DSP_SPEED, &i);
  
  i=1;
  myioctl(audio_fd, SNDCTL_DSP_STEREO, &i);
  
  myioctl(audio_fd, SNDCTL_DSP_GETFMTS, &i);
  
  if (i&=AFMT_S16_LE)    
    myioctl(audio_fd, SNDCTL_DSP_SETFMT, &i);
  else
    fprintf(stderr, "Could not play signed 16 data\n");

  fprintf(stderr, " configured audio device\n" );

    
  // Initialize external data (all sounds) at start, keep static.
  fprintf( stderr, "I_InitSound: ");
  
  for (i=1 ; i<NUMSFX ; i++)
  { 
    // Alias? Example is the chaingun sound linked to pistol.
    if (!S_sfx[i].link)
    {
      // Load data from WAD file.
      S_sfx[i].data = getsfx( S_sfx[i].name, &lengths[i] );
    }	
    else
    {
      // Previously loaded already?
      S_sfx[i].data = S_sfx[i].link->data;
      lengths[i] = lengths[(S_sfx[i].link - S_sfx)/sizeof(sfxinfo_t)];
    }
  }

  fprintf( stderr, " pre-cached all sound data\n");
  
  // Now initialize mixbuffer with zero.
  for ( i = 0; i< MIXBUFFERSIZE; i++ )
    mixbuffer[i] = 0;
  
  // Finished initialization.
  fprintf(stderr, "I_InitSound: sound module ready\n");
    
#endif
}




//
// MUSIC API.
// Still no music done.
// Remains. Dummies.
//
void I_InitMusic(void)		{ }
void I_ShutdownMusic(void)	{ }

static int	looping=0;
static int	musicdies=-1;

void I_PlaySong(int handle, int looping)
{
  // UNUSED.
  handle = looping = 0;
  musicdies = gametic + TICRATE*30;
}

void I_PauseSong (int handle)
{
  // UNUSED.
  handle = 0;
}

void I_ResumeSong (int handle)
{
  // UNUSED.
  handle = 0;
}

void I_StopSong(int handle)
{
  // UNUSED.
  handle = 0;
  
  looping = 0;
  musicdies = 0;
}

void I_UnRegisterSong(int handle)
{
  // UNUSED.
  handle = 0;
}

int I_RegisterSong(void* data)
{
  // UNUSED.
  data = NULL;
  
  return 1;
}

// Is the song playing?
int I_QrySongPlaying(int handle)
{
  // UNUSED.
  handle = 0;
  return looping || musicdies > gametic;
}



//
// Experimental stuff.
// A Linux timer interrupt, for asynchronous
//  sound output.
// I ripped this out of the Timer class in
//  our Difference Engine, including a few
//  SUN remains...
//  
#ifdef sun
    typedef     sigset_t        tSigSet;
#else    
    typedef     int             tSigSet;
#endif


// We might use SIGVTALRM and ITIMER_VIRTUAL, if the process
//  time independend timer happens to get lost due to heavy load.
// SIGALRM and ITIMER_REAL doesn't really work well.
// There are issues with profiling as well.
static int /*__itimer_which*/  itimer = ITIMER_REAL;

static int sig = SIGALRM;

// Interrupt handler.
void I_HandleSoundTimer( int ignore )
{
  // Debug.
  //fprintf( stderr, "%c", '+' ); fflush( stderr );
  
  // Feed sound device if necesary.
  if ( flag )
  {
    // See I_SubmitSound().
    // Write it to DSP device.
    write(audio_fd, mixbuffer, SAMPLECOUNT*BUFMUL);

    // Reset flag counter.
    flag = 0;
  }
  else
    return;
  
  // UNUSED, but required.
  ignore = 0;
  return;
}

// Get the interrupt. Set duration in millisecs.
int I_SoundSetTimer( int duration_of_tick )
{
  // Needed for gametick clockwork.
  struct itimerval    value;
  struct itimerval    ovalue;
  struct sigaction    act;
  struct sigaction    oact;

  int res;
  
  // This sets to SA_ONESHOT and SA_NOMASK, thus we can not use it.
  //     signal( _sig, handle_SIG_TICK );
  
  // Now we have to change this attribute for repeated calls.
  act.sa_handler = I_HandleSoundTimer;
#ifndef sun    
  //ac	t.sa_mask = _sig;
#endif
  act.sa_flags = SA_RESTART;
  
  sigaction( sig, &act, &oact );

  value.it_interval.tv_sec    = 0;
  value.it_interval.tv_usec   = duration_of_tick;
  value.it_value.tv_sec       = 0;
  value.it_value.tv_usec      = duration_of_tick;

  // Error is -1.
  res = setitimer( itimer, &value, &ovalue );

  // Debug.
  if ( res == -1 )
    fprintf( stderr, "I_SoundSetTimer: interrupt n.a.\n");
  
  return res;
}


// Remove the interrupt. Set duration to zero.
void I_SoundDelTimer()
{
  // Debug.
  if ( I_SoundSetTimer( 0 ) == -1)
    fprintf( stderr, "I_SoundDelTimer: failed to remove interrupt. Doh!\n");
}
#endif
