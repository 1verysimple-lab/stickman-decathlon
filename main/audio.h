#pragma once

#include "esp_err.h"
#include "driver/i2c_master.h"

typedef enum {
    SND_SPLASH,
    SND_HORN,
    SND_COUNTDOWN,   /* "3, 2, 1, ROW!" */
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

/** Fire-and-forget: mix `snd` in at `gain` (0..1). Overlapping plays are mixed. */
void audio_play(sound_t snd, float gain);
