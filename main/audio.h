#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

typedef enum {
    SND_SPLASH,
    SND_HORN,
    SND_COUNTDOWN,   /* "3, 2, 1, ROW!" */
    /* shared stadium sounds (game_sounds/) */
    SND_BANG,        /* starter pistol */
    SND_BELL,        /* last lap, judges */
    SND_CHEER,       /* crowd: finish, record, good throw */
    SND_CLACK,       /* skate pop, pedal stroke */
    SND_FANFARE,     /* new record */
    SND_OOH,         /* crowd groan: foul, wipeout */
    SND_RUMBLE,      /* wheels on wood (retrigger ~1 s, pitch = speed) */
    SND_SCRAPE,      /* rail hit, bail */
    SND_SPLASH_BIG,  /* dive entry */
    SND_STROKE,      /* swim stroke */
    SND_THOCK,       /* arrow hits */
    SND_THUD,        /* landings */
    SND_WHISTLE,     /* foul, false start */
    SND_WHOOSH,      /* throws, take-offs */
    SND_COUNT_
} sound_t;

/* Word onsets in 321row.wav (measured from the file's loudness envelope).
 * The on-screen countdown is driven by these so picture and voice stay in sync. */
#define CUE_2    0.99f
#define CUE_1    1.85f
#define CUE_ROW  2.84f

/** Bring up the ES8311 codec + speaker amp and start the mixer task.
 *  `bus` is the on-board I2C bus (shared with the IMU); `rev` is 10 or 12. */
esp_err_t audio_init(i2c_master_bus_handle_t bus, int rev);

/** Fire-and-forget: mix `snd` in at `gain` (0..1) and normal speed. */
void audio_play(sound_t snd, float gain);

/** Fire-and-forget with variable playback speed (`pitch` e.g. 0.85..1.25). */
void audio_play_pitch(sound_t snd, float gain, float pitch);

/** Synthesize a smooth chime / sweep tone (Hz) for combos, boosts, gates, or bonks. */
void audio_tone(float freq_start, float freq_end, int ms, float gain);

/** Set dynamic rushing-water background ambience level (0..1). */
void audio_set_water_level(float level);

/** Master mute toggle. */
void audio_enable(bool on);
bool audio_enabled(void);
