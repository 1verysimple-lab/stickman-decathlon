#pragma once

/*
 * Procedural stickman. Angles are radians measured from straight down
 * (0 = hanging/standing straight), positive = forward (the way he faces, +x).
 */

#include <stdint.h>

typedef struct {
    float lean;              /* torso lean forward */
    float hip[2], knee[2];   /* [0] = far leg, [1] = near leg; knee bends the shin back */
    float sh[2], elb[2];     /* shoulders (absolute), elbows bend the forearm forward */
    float hip_dy;            /* raise (-) / lower (+) the hips, in px at scale 1 */
} stick_pose_t;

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
/** Linear blend a->b by k (0..1). */
void stick_pose_mix(stick_pose_t *out, const stick_pose_t *a, const stick_pose_t *b, float k);
