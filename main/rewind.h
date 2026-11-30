#pragma once

/*
 * Replays for every event. While an event runs, the app saves a copy of the
 * event's state after every update (into PSRAM). Playing back means copying a
 * saved state back in and calling the event's normal render(), so the replay
 * shows exactly what was on screen: rivals, flags, splashes and all.
 *
 *  - Races keep a rolling window: the replay is the last `replay_secs`.
 *  - Attempt events (attempts_t, or anything calling rewind_attempt_done)
 *    keep the best attempt, so the replay is your best throw / dive.
 */

#include <stdbool.h>
#include "event.h"

/** Get ready to record `ev` (call before ev->start()). */
void rewind_begin(const event_def_t *ev);
/** Save this frame (call after each ev->update()). */
void rewind_record(float dt);
/** An attempt just ended. `best` = it's the best so far: keep it for the replay.
 *  Recording then starts afresh for the next attempt. */
void rewind_attempt_done(bool best);

/** Races: "the finish is now". The replay then ends ~1.5 s after this moment
 *  instead of at the very last frame (which is the post-race screen). */
void rewind_mark_finish(void);

/** Races: put the event back exactly as it was when you crossed the line (for a
 *  photo finish). False if there's no marked finish in the recording. */
bool rewind_show_finish(void);

/** Is there anything to replay? */
bool rewind_available(void);
/** Start playing back at `speed` (0.5 = half speed). */
void rewind_play(float speed);
/** Advance playback and restore that frame's state. False once it's over. */
bool rewind_step(float dt);
/** 0..1 through the replay. */
float rewind_progress(void);
/** True when the replay is the kept best attempt (not the last seconds). */
bool rewind_is_best_attempt(void);
