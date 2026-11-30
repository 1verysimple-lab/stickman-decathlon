#pragma once

/*
 * Procedural stickman. Angles are radians measured from straight down
 * (0 = hanging/standing straight), positive = forward (the way he faces, +x).
 */

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float lean;              /* torso lean forward */
    float hip[2], knee[2];   /* [0] = far leg, [1] = near leg; knee bends the shin back */
    float sh[2], elb[2];     /* shoulders (absolute), elbows bend the forearm forward */
    float hip_dy;            /* raise (-) / lower (+) the hips, in px at scale 1 */
    float head;              /* head tilt relative to the torso (+ = chin down / forward) */
} stick_pose_t;

/* Headband ribbon: a short spring-and-mass chain tied to the back of the head.
 * Keep one in the event's state (so replays show it), call stick_ribbon_follow*
 * once per update, and pass it to stick_style() before drawing. */
#define RIBBON_N 4
typedef struct {
    float x[RIBBON_N], y[RIBBON_N], vx[RIBBON_N], vy[RIBBON_N];
    bool init;
} stick_ribbon_t;

/** Style for the NEXT stick_draw / stick_draw_rot call only: headband colour
 *  (0 = none) and an optional ribbon. */
void stick_style(uint16_t band, const stick_ribbon_t *ribbon);
/** Style the next figure as the player: their headband, ribbon and trophy gear. */
void stick_style_me(const stick_ribbon_t *ribbon);

/** Move the ribbon with the head. `air_vx/vy` = how the air moves past the
 *  athlete on screen in px/s (e.g. -speed * pixels_per_metre for a runner
 *  that the camera follows), so it streams out behind even when he's fixed
 *  on screen. */
void stick_ribbon_follow(stick_ribbon_t *r, float x, float y_feet, float s, const stick_pose_t *p,
                         float air_vx, float air_vy, float dt);
void stick_ribbon_follow_rot(stick_ribbon_t *r, float hx, float hy, float s, const stick_pose_t *p, float rot,
                             float air_vx, float air_vy, float dt);

/** Faded "smear" copy of the figure for fast moves (spins, flips). */
void stick_draw_ghost(float hx, float hy, float s, const stick_pose_t *p, float rot, uint16_t col, uint8_t alpha);

/** Trophy gear the player wears (bits, same order as gear_id_t in trophies.h).
 *  Drawn on the figure styled with the player's headband colour only. */
#define STICK_GEAR_SHADES  0x01
#define STICK_GEAR_CAPE    0x02
#define STICK_GEAR_RAINBOW 0x04
#define STICK_GEAR_GOLD    0x08   /* the app turns the headband gold */
#define STICK_GEAR_CROWN   0x10
void stick_player_gear(uint8_t bits);

/** The athlete's colours (the active player's nation), set by the app. */
void stick_player_set(uint16_t body, uint16_t band);
uint16_t stick_player_body(void);
uint16_t stick_player_band(void);

/** Draw facing right with feet on y_feet. Height ~ 95 px at scale 1. */
void stick_draw(float x, float y_feet, float scale, const stick_pose_t *p, uint16_t body, uint16_t head);

/** Same figure drawn around its hip at (hx, hy), rotated by `rot` radians
 *  (negative = head goes forward, i.e. a forward somersault; pi = upside down).
 *  For dives, flips and replays. */
void stick_draw_rot(float hx, float hy, float scale, const stick_pose_t *p, float rot, uint16_t body, uint16_t head);

/** Where a hand ends up for this pose (side 0 = far, 1 = near) — for holding things. */
void stick_hand(float x, float y_feet, float scale, const stick_pose_t *p, int side, float *hx, float *hy);

/** Ground shadow under the figure. */
void stick_shadow(float x, float y_feet, float scale);

void stick_pose_stand(stick_pose_t *p);
/** Running cycle. phase in radians, speed01 0 (jog) .. 1 (full sprint). */
void stick_pose_run(stick_pose_t *p, float phase, float speed01);
/** Crouched "set" position for a sprint start. */
void stick_pose_set(stick_pose_t *p);
/** Arms up celebration; t animates a little bounce. */
void stick_pose_victory(stick_pose_t *p, float t);

/* Victory dances (trophy unlocks). The player celebrates with their own. */
enum { DANCE_CLASSIC, DANCE_WINDMILL, DANCE_JACKS, DANCE_ROBOT, DANCE_COUNT };
void stick_pose_dance(stick_pose_t *p, int dance, float t);
void stick_player_dance(int dance);
/** The player's celebration: their chosen dance. */
void stick_pose_celebrate(stick_pose_t *p, float t);
/** Linear blend a->b by k (0..1). */
void stick_pose_mix(stick_pose_t *out, const stick_pose_t *a, const stick_pose_t *b, float k);
