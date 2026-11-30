/*
 * Menu theme: an original 8-bar chiptune loop (C major, ~150 bpm), played
 * quietly on the menu screens. Format as for the anthems: (midi note, 10 ms
 * ticks) pairs, note 0 = rest; melody on the pulse voice, bass on the triangle.
 */

#include <stdbool.h>
#include <stdint.h>
#include "audio.h"
#include "music.h"

#define E 20    /* eighth */
#define Q 40    /* quarter */

static const uint8_t s_mel[] = {
    /* 1 */ 72, E, 76, E, 79, E, 84, Q + E, 79, E, 81, E,
    /* 2 */ 76, Q, 72, E, 74, E, 76, Q, 0, E, 67, E,
    /* 3 */ 69, E, 72, E, 77, E, 81, Q + E, 79, E, 77, E,
    /* 4 */ 76, Q, 74, E, 72, E, 74, 2 * Q,
    /* 5 */ 72, E, 76, E, 79, E, 84, Q + E, 83, E, 81, E,
    /* 6 */ 81, Q, 77, E, 81, E, 84, Q, 83, E, 81, E,
    /* 7 */ 79, E, 76, E, 72, E, 76, E, 74, Q, 79, Q,
    /* 8 */ 84, 3 * Q, 0, Q,
};

static const uint8_t s_bass[] = {
    /* C  */ 48, Q, 55, Q, 48, Q, 55, Q,
    /* Am */ 45, Q, 52, Q, 45, Q, 52, Q,
    /* F  */ 41, Q, 48, Q, 41, Q, 48, Q,
    /* G  */ 43, Q, 50, Q, 43, Q, 50, Q,
    /* C  */ 48, Q, 55, Q, 48, Q, 55, Q,
    /* F  */ 41, Q, 48, Q, 41, Q, 48, Q,
    /* C G */ 48, Q, 55, Q, 43, Q, 50, Q,
    /* C  */ 48, 2 * Q, 0, 2 * Q,
};

static bool s_on = true, s_playing;

void music_enable(bool on)
{
    s_on = on;
    if (!on && s_playing) {
        audio_tune_stop();
        s_playing = false;
    }
}

bool music_enabled(void) { return s_on; }

void music_update(bool want)
{
    if (!s_on || !want) {
        if (s_playing) {
            audio_tune_stop();   /* an event is starting (or the player muted it) */
            s_playing = false;
        }
        return;
    }
    if (!audio_tune_playing()) {
        /* (re)start the loop, unless something else (an anthem) just finished or is playing */
        audio_tune_play(s_mel, sizeof(s_mel) / 2, s_bass, sizeof(s_bass) / 2, 0.22f);
        s_playing = true;
    }
}

bool music_playing(void) { return s_playing; }

void music_release(void)
{
    s_playing = false;   /* someone else (an anthem) took over the tune player */
}
