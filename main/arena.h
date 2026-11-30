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
/** Rival finish times for a timed event. With no record yet they are `def`;
 *  once you have a PB they chase it: 3% faster, 1% slower and 7% slower.
 *  With an online target set (world / nation / region record) the leader
 *  runs the record itself and the others trail it by 2% and 6%. */
void arena_rival_times(int ev, const float def[3], float out[3]);

/** The record to compete against this event (set by the app before start):
 *  perf < 0 = none (race your PB). `label` e.g. "WR", `who` e.g. "BOLT us". */
void arena_set_target(float perf, const char *label, const char *who);
float arena_target(void);
const char *arena_target_label(void);
/** Field events: a flagged record line at screen x (only if a target is set). */
void arena_target_line(float x, float y_ground);
/** True if rows [y0, y1) overlap the strip being drawn. */
bool arena_rows(int y0, int y1);

/** Sky, sun, stands with crowd (parallax 0.5) and ad boards. cam_px = camera x in pixels. */
void arena_stadium(float cam_px, bool excited, float t);

/* ---- the CPU rivals' nations (picked by the app before each event; 255 = none) ---- */
void arena_set_rivals(const uint8_t nat[3]);
uint8_t arena_rival_nation(int i);

/* ---- weather (stadium events): wind in m/s, + = tailwind (the way you run / throw) ---- */
void arena_set_weather(float wind, bool rain, bool night);
float arena_wind(void);
bool arena_rain(void);
bool arena_night(void);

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

/* ---- ring track (swimming, discus): tilt rolls a ball around a circular track ----
 * The ball is a marble in water: tilt accelerates it, it glides, and hitting
 * the inner or outer wall bounces it and takes speed off. Progress is counted
 * in degrees around the centre. */
#define RING_CX   240.0f
#define RING_CY   262.0f
#define RING_RIN  70.0f
#define RING_ROUT 170.0f
#define RING_BALL 13.0f
typedef struct {
    float x, y, vx, vy;
    float roll0, pitch0;
    float deg;          /* signed degrees travelled around the centre */
    float prev_ang;
    int wall_hits;
    float wall_flash;   /* >0 right after a wall hit (for drawing) */
} ringball_t;

/** Put the ball mid-track at angle `ang_deg` (0 = top, clockwise) and take the current hold as level. */
void ringball_reset(ringball_t *b, float ang_deg);
void ringball_update(ringball_t *b, float dt);
/** Speed around the track, px/s. */
float ringball_speed(const ringball_t *b);
/** Angular speed around the centre, deg/s (signed). */
float ringball_ang_speed(const ringball_t *b);
/** Pool-style track: deck, water ring, lane lines. */
void ringball_draw_track(uint16_t water, uint16_t deck);
void ringball_draw_ball(const ringball_t *b, uint16_t col);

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


/** Wheels-on-wood loop: retriggers the rumble clip with pitch and volume
 *  following `speed01` (0..1). Keep one float per event for the timer. */
void arena_rumble(float *timer, float speed01, float dt);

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
