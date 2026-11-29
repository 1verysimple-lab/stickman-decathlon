#include <math.h>
#include <string.h>
#include "gfx.h"
#include "stickman.h"

#define THIGH   24.0f
#define SHIN    24.0f
#define TORSO   30.0f
#define UPARM   17.0f
#define FOREARM 16.0f
#define HEAD_R  8.0f
#define LIMB_W  5.0f

static inline void limb_end(float x, float y, float ang, float len, float *ox, float *oy)
{
    *ox = x + sinf(ang) * len;
    *oy = y + cosf(ang) * len;
}

static void seg(float x0, float y0, float x1, float y1, float w, uint16_t c)
{
    gfx_line(x0, y0, x1, y1, w, c);
    gfx_fill_circle(x1, y1, w * 0.5f, c);   /* rounded joint */
}

/* All limb angles are absolute (from straight down), so rotating the whole
 * figure about the hip is just adding `rot` to each of them. */
static void draw_leg(float hx, float hy, float hip, float knee, float s, float rot, uint16_t c)
{
    float kx, ky, fx, fy, tx, ty;
    limb_end(hx, hy, hip + rot, THIGH * s, &kx, &ky);
    limb_end(kx, ky, hip - knee + rot, SHIN * s, &fx, &fy);
    seg(hx, hy, kx, ky, LIMB_W * s, c);
    seg(kx, ky, fx, fy, LIMB_W * s, c);
    /* little foot, perpendicular to the shin, pointing forward */
    limb_end(fx, fy, hip - knee + rot + 1.5708f, 6.0f * s, &tx, &ty);
    seg(fx, fy, tx, ty, LIMB_W * s * 0.9f, c);
}

static void draw_arm(float sx, float sy, float sh, float elb, float s, float rot, uint16_t c)
{
    float ex, ey, hx, hy;
    limb_end(sx, sy, sh + rot, UPARM * s, &ex, &ey);
    limb_end(ex, ey, sh + elb + rot, FOREARM * s, &hx, &hy);
    seg(sx, sy, ex, ey, LIMB_W * s * 0.9f, c);
    seg(ex, ey, hx, hy, LIMB_W * s * 0.9f, c);
}

static uint16_t darker(uint16_t c)
{
    /* halve each channel of a byte-swapped RGB565 colour */
    uint16_t v = (uint16_t)((c >> 8) | (c << 8));
    v = (uint16_t)((v >> 1) & 0x7BEF);
    return (uint16_t)((v >> 8) | (v << 8));
}

void stick_shadow(float x, float y_feet, float scale)
{
    gfx_fill_circle_alpha(x, y_feet + 2.0f * scale, 14.0f * scale, RGB(0, 0, 0), 70);
}

void stick_draw_rot(float hx, float hy, float s, const stick_pose_t *p, float rot, uint16_t body, uint16_t head)
{
    float shx, shy;
    const float torso = 3.14159265f - p->lean + rot;   /* torso goes up */
    limb_end(hx, hy, torso, TORSO * s, &shx, &shy);
    const uint16_t far = darker(body);

    draw_leg(hx, hy, p->hip[0], p->knee[0], s, rot, far);
    draw_arm(shx, shy, p->sh[0], p->elb[0], s, rot, far);

    seg(hx, hy, shx, shy, LIMB_W * s * 1.15f, body);
    float headx, heady;
    limb_end(shx, shy, torso, (HEAD_R + 3.0f) * s, &headx, &heady);
    gfx_fill_circle(headx, heady, HEAD_R * s, head);

    draw_leg(hx, hy, p->hip[1], p->knee[1], s, rot, body);
    draw_arm(shx, shy, p->sh[1], p->elb[1], s, rot, body);
}

void stick_draw(float x, float y_feet, float s, const stick_pose_t *p, uint16_t body, uint16_t head)
{
    stick_draw_rot(x, y_feet - (THIGH + SHIN) * s * 0.96f + p->hip_dy * s, s, p, 0.0f, body, head);
}

void stick_hand(float x, float y_feet, float s, const stick_pose_t *p, int side, float *hx, float *hy)
{
    const float hipy = y_feet - (THIGH + SHIN) * s * 0.96f + p->hip_dy * s;
    float shx, shy, ex, ey;
    limb_end(x, hipy, 3.14159265f - p->lean, TORSO * s, &shx, &shy);
    limb_end(shx, shy, p->sh[side], UPARM * s, &ex, &ey);
    limb_end(ex, ey, p->sh[side] + p->elb[side], FOREARM * s, hx, hy);
}

void stick_pose_stand(stick_pose_t *p)
{
    memset(p, 0, sizeof(*p));
    p->sh[0] = 0.12f;
    p->sh[1] = -0.08f;
    p->elb[0] = p->elb[1] = 0.15f;
    p->knee[0] = p->knee[1] = 0.05f;
}

void stick_pose_run(stick_pose_t *p, float ph, float k)
{
    const float swing = 0.30f + 0.55f * k;
    p->lean = 0.10f + 0.22f * k;
    for (int i = 0; i < 2; i++) {
        const float q = ph + (i ? 3.14159265f : 0.0f);
        p->hip[i] = 0.12f + swing * sinf(q);
        /* knee folds most while the leg swings through (recovery) */
        p->knee[i] = 0.15f + (0.5f + 1.0f * k) * fmaxf(0.0f, cosf(q));
        /* arms oppose the same-side leg */
        p->sh[i] = 0.1f - 1.15f * swing * sinf(q);
        p->elb[i] = 1.35f;
    }
    p->hip_dy = -3.0f * fabsf(cosf(ph)) * (0.4f + 0.6f * k);
}

void stick_pose_set(stick_pose_t *p)
{
    memset(p, 0, sizeof(*p));
    p->lean = 1.25f;
    p->hip[0] = 1.25f;   /* front leg tucked */
    p->knee[0] = 2.0f;
    p->hip[1] = 0.35f;   /* back leg extended behind */
    p->knee[1] = 1.15f;
    p->sh[0] = p->sh[1] = 0.05f;
    p->elb[0] = p->elb[1] = 0.0f;
    p->hip_dy = 14.0f;
}

void stick_pose_victory(stick_pose_t *p, float t)
{
    stick_pose_stand(p);
    const float b = 0.15f * sinf(t * 9.0f);
    p->sh[0] = 2.75f + b;
    p->sh[1] = 2.55f - b;
    p->elb[0] = p->elb[1] = 0.25f;
    p->hip_dy = -4.0f * fabsf(sinf(t * 4.5f));
}

void stick_pose_mix(stick_pose_t *o, const stick_pose_t *a, const stick_pose_t *b, float k)
{
    const float *pa = (const float *)a, *pb = (const float *)b;
    float *po = (float *)o;
    for (size_t i = 0; i < sizeof(*o) / sizeof(float); i++) {
        po[i] = pa[i] + (pb[i] - pa[i]) * k;
    }
}
