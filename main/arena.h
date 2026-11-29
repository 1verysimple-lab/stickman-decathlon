#pragma once

/* Shared pieces for the stadium events: background, colours, run-up physics,
 * aim gauge and the three-attempt tracker used by the field events. */

#include <stdbool.h>
#include <stdint.h>
#include "gfx.h"

#define C_SKY     RGB(110, 175, 235)
#define C_STAND   RGB(62, 66, 86)
#define C_TRACK   RGB(196, 84, 60)
#define C_TRACK_D RGB(176, 72, 52)
#define C_LINE    RGB(240, 240, 240)
#define C_GRASS   RGB(56, 142, 60)
#define C_GRASS_D RGB(48, 126, 52)
#define C_SAND    RGB(226, 200, 130)
#define C_WHITE   RGB(255, 255, 255)
#define C_BLACK   RGB(0, 0, 0)
#define C_YELLOW  RGB(255, 214, 60)
#define C_GOLD    RGB(255, 200, 40)
#define C_RED     RGB(229, 57, 53)
#define C_GREEN   RGB(102, 230, 120)
#define C_ORANGE  RGB(255, 140, 0)
#define C_DARK    RGB(10, 20, 40)
#define C_LBLUE   RGB(130, 200, 255)
#define C_CYAN    RGB(60, 225, 255)
#define C_GREY    RGB(110, 120, 140)

#define ARENA_GROUND_TOP 222   /* everything below is the field */

uint32_t arena_hash(int k);
float arena_frand(void);
static inline float arena_clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}
/** True if rows [y0, y1) overlap the strip being drawn. */
bool arena_rows(int y0, int y1);

/** Sky, sun, stands with crowd (parallax 0.5) and ad boards. cam_px = camera x in pixels. */
void arena_stadium(float cam_px, bool excited, float t);

/** Shake-to-run: move speed v towards what the shake rate earns (vtop ceiling). */
float arena_run_speed(float v, float shake_rate, float vtop, float dt);

/** Shake meter + speed readout in the HUD band. */
void arena_shake_meter(int x, int y, float rate, float v);

/** Aim gauge 0..90 degrees with a green sweet-spot band. */
void arena_angle_gauge(int x, int y, float deg, float sweet_lo, float sweet_hi);

/* ---- rhythm running (kayak-style): tilt left / right alternately ----
 * Each alternating tilt past the threshold is a stride. Cadence sets the
 * speed (~3.2 strides/s = full speed) and a steady rhythm adds up to 18%. */
#define TILTRUN_TH 0.22f   /* ~13 degrees from the start hold */
typedef struct {
    float center;          /* roll at the start hold */
    float rel;             /* current roll relative to it */
    int side;              /* side of the last stride (-1 / 1, 0 none) */
    float t, last_t, prev_dt;
    float cad;             /* strides per second, smoothed */
    float steady;          /* 0..1 rhythm consistency */
    uint32_t strides;
} tiltrun_t;

/** Take the current hold as neutral and clear the rhythm. */
void tiltrun_reset(tiltrun_t *r);
/** Detect strides (tick on each) and return the new speed for this frame. */
float tiltrun_update(tiltrun_t *r, float v, float vtop, float dt);
/** L/R meter with the next side lit, plus cadence. */
void tiltrun_meter(const tiltrun_t *r, int x, int y);

/* ---- action cues: tell the player what to do without looking at the screen ---- */
typedef enum {
    CUE_FLICK,      /* rising whoop + short-short buzz: jump / hop / push off now */
    CUE_THROW,      /* wind-up swoosh + one long buzz: thrust now */
    CUE_TAP,        /* two high beeps + short-long buzz: tap the screen now */
    CUE_TWIST,      /* wobble + three quick ticks: twist now */
    CUE_AIM_OK,     /* bright tick: tilt is in the sweet spot */
    CUE_RELEASE,    /* ding + tick: facing the field, let go now */
    CUE_HEARTBEAT,  /* thump-thump: you're tired, ease off */
} cue_t;

void cue(cue_t c);
/** Call once per frame (app loop) to play scheduled multi-note cues. */
void cue_tick(float dt);

/** Parking-sensor beeper: beeps get faster and higher as `remaining` (m)
 *  shrinks inside `range`. Silent outside it. One per event. */
typedef struct { float acc; } cue_approach_t;
void cue_approach(cue_approach_t *a, float remaining, float range, float dt);

/* ---- rising bar (high jump, pole vault): 3 tries per height, out after 3 misses ---- */
typedef struct {
    float bar;        /* current height */
    float step, max;
    float best;       /* highest cleared, < 0 = none yet */
    int tries;        /* misses at the current height */
    bool out;         /* finished (three misses, or cleared the top height) */
} bar_t;

void bar_init(bar_t *b, float start, float step, float max);
/** Record a jump at the current height; advances or ends the competition. */
void bar_result(bar_t *b, bool cleared);
/** HUD: current bar height, tries (O = clear, X = miss) and best. */
void bar_draw(const bar_t *b, const char *title);

/* ---- three attempts, best counts ---- */
#define ATTEMPTS 3
typedef struct {
    float mark[ATTEMPTS];   /* metres, < 0 = foul */
    int n;                  /* attempts done */
} attempts_t;

void attempts_add(attempts_t *a, float mark);
/** Best valid mark, or -1 if all fouls. */
float attempts_best(const attempts_t *a);
/** "ATTEMPT 2/3" and the marks so far, top-right of the HUD. */
void attempts_draw(const attempts_t *a);
