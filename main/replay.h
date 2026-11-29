#pragma once

/*
 * Shared action replay: an event records the stickman every frame (screen
 * position of the hip, rotation, pose, and a background offset so motion still
 * reads), then plays it back in slow motion on a plain scrolling grid.
 * ~15 s of recording at 40 fps.
 */

#include <stdbool.h>
#include "stickman.h"
#include "event.h"

void replay_clear(void);
/** Record one frame. t = event time (s); bgx/bgy = how far the scenery has scrolled (px). */
void replay_rec(float t, float hx, float hy, float scale, float rot, float bgx, float bgy, const stick_pose_t *p);
int replay_frames(void);

/** Start playback at `speed` (0.5 = half speed). */
void replay_start(float speed);
/** Advance playback; true when finished (or skipped with a tap / button). */
bool replay_update(float dt, const ev_input_t *in);
void replay_render(const char *title);
