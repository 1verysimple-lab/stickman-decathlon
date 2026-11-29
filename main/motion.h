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
