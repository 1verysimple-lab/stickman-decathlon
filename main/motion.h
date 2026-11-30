#pragma once

/*
 * Motion toolkit shared by all decathlon events. Features are computed from
 * every 200 Hz IMU sample on the IMU task; getters are safe from the game loop.
 */

#include <stdbool.h>
#include <stdint.h>

void motion_init(void);

/** Clear counters, peaks and the stride history (call when an event starts). */
void motion_reset(void);

/* ---- Shake (running events) ----
 * A "stride" is one direction reversal of a vigorous shake along whichever
 * axis you're shaking (so any grip works). */

/** Strides per second over the last ~0.7 s. Brisk shaking ~10-16. */
float motion_shake_rate(void);
/** Strides since motion_reset(). */
uint32_t motion_stride_count(void);
/** Smoothed dynamic acceleration (gravity removed), in g. Calm ~0.05. */
float motion_shake_energy(void);

/* ---- Hits (shot put, throws) ---- */

/** Largest dynamic acceleration magnitude (g) since the last clear. */
float motion_peak_g(void);
void motion_clear_peak(void);

/** Peaks since the previous call, then reset: any-direction dynamic g, and
 *  upward g (along gravity, i.e. a lift/flick of the board). Short spikes are
 *  never missed because they're latched at 200 Hz. */
void motion_take_peaks(float *dyn_g, float *up_g);

/** Largest rotation rate (deg/s, any axis) since the previous call, then reset. */
float motion_take_gyro_peak(void);

/* ---- Spin (discus) ----
 * Rotation around the vertical (gravity) axis: turn yourself, or turn the board
 * like a dial. Signed; direction doesn't matter to the events. */

/** Smoothed spin rate in deg/s. */
float motion_spin_rate(void);
/** Degrees turned since motion_spin_zero(). */
float motion_spin_deg(void);
void motion_spin_zero(void);

/* ---- Tilt (rhythm running, like the kayak) ----
 * Fast-filtered (tau ~40 ms) gravity direction in board axes: sine of the
 * left/right roll (X) and forward/back pitch (Y). Signed, -1..1. */
float motion_roll(void);
/** Daily challenge MIRROR: swap left and right for every event that reads motion_roll(). */
void motion_set_mirror(bool on);
float motion_pitch(void);

/* ---- Aim (throws, jumps) ---- */

/** Remember the current hold as "level" (0 degrees). */
void motion_set_tilt_ref(void);
/** Degrees the board is tilted away from the reference hold (any direction), 0..180. */
float motion_tilt_deg(void);
