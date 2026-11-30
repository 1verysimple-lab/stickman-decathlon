#include <math.h>
#include <string.h>
#include "gfx.h"
#include "stickman.h"

/* segment lengths at scale 1 */
#define THIGH   24.0f
#define SHIN    24.0f
#define TORSO   28.0f
#define NECK    4.0f
#define UPARM   17.0f
#define FOREARM 16.0f
#define HEAD_R  8.0f
#define FOOT    6.5f

/* line weights at scale 1: heavy core, lighter extremities */
#define W_TORSO   7.0f
#define W_THIGH   6.0f
#define W_SHIN    4.6f
#define W_UPARM   5.0f
#define W_FOREARM 3.8f
#define W_NECK    3.4f

static struct {
    uint16_t band;
    const stick_ribbon_t *ribbon;
    uint16_t player_body, player_band;
    uint8_t player_gear;
    uint8_t player_dance;
    bool me;                 /* the next figure is the player (wears the gear) */
} s_st = {0, NULL, RGB(255, 214, 60), 0, 0, 0, false};

static inline void limb_end(float x, float y, float ang, float len, float *ox, float *oy)
{
    *ox = x + sinf(ang) * len;
    *oy = y + cosf(ang) * len;
}

/* tapered segment: width w0 at the start, w1 at the end, round joints */
static void seg(float x0, float y0, float x1, float y1, float w0, float w1, uint16_t c)
{
    const float w = 0.5f * (w0 + w1);
    gfx_line(x0, y0, x1, y1, w, c);
    gfx_fill_circle(x0, y0, w0 * 0.55f, c);
    gfx_fill_circle(x1, y1, w1 * 0.5f, c);
}

static uint16_t darker(uint16_t c)
{
    /* halve each channel of a byte-swapped RGB565 colour */
    uint16_t v = (uint16_t)((c >> 8) | (c << 8));
    v = (uint16_t)((v >> 1) & 0x7BEF);
    return (uint16_t)((v >> 8) | (v << 8));
}

/* ---------- skeleton (forward kinematics from the pelvis) ---------- */

typedef struct {
    float hx, hy;            /* pelvis */
    float shx, shy;          /* shoulders */
    float nx, ny;            /* top of the neck */
    float headx, heady;      /* head centre */
    float knot_x, knot_y;    /* back of the head, where the headband ties */
    float head_ang;          /* head axis (from straight down) */
    float kx[2], ky[2], fx[2], fy[2], tx[2], ty[2];   /* knee, ankle, toe */
    float ex[2], ey[2], wx[2], wy[2];                 /* elbow, wrist */
} skel_t;

static void solve(skel_t *k, float hx, float hy, float s, const stick_pose_t *p, float rot)
{
    k->hx = hx;
    k->hy = hy;
    const float torso = 3.14159265f - p->lean + rot;   /* torso goes up */
    limb_end(hx, hy, torso, TORSO * s, &k->shx, &k->shy);
    limb_end(k->shx, k->shy, torso, NECK * s, &k->nx, &k->ny);
    /* the head tilts on its own (chin down = forward) */
    k->head_ang = torso - p->head;
    limb_end(k->nx, k->ny, k->head_ang, HEAD_R * s, &k->headx, &k->heady);
    limb_end(k->headx, k->heady, k->head_ang + 1.5708f, HEAD_R * 0.9f * s, &k->knot_x, &k->knot_y);   /* behind */
    for (int i = 0; i < 2; i++) {
        limb_end(hx, hy, p->hip[i] + rot, THIGH * s, &k->kx[i], &k->ky[i]);
        limb_end(k->kx[i], k->ky[i], p->hip[i] - p->knee[i] + rot, SHIN * s, &k->fx[i], &k->fy[i]);
        limb_end(k->fx[i], k->fy[i], p->hip[i] - p->knee[i] + rot + 1.5708f, FOOT * s, &k->tx[i], &k->ty[i]);
        limb_end(k->shx, k->shy, p->sh[i] + rot, UPARM * s, &k->ex[i], &k->ey[i]);
        limb_end(k->ex[i], k->ey[i], p->sh[i] + p->elb[i] + rot, FOREARM * s, &k->wx[i], &k->wy[i]);
    }
}

static void draw_leg(const skel_t *k, int i, float s, uint16_t c)
{
    seg(k->hx, k->hy, k->kx[i], k->ky[i], W_THIGH * s, W_THIGH * 0.85f * s, c);
    seg(k->kx[i], k->ky[i], k->fx[i], k->fy[i], W_SHIN * 1.1f * s, W_SHIN * 0.8f * s, c);
    seg(k->fx[i], k->fy[i], k->tx[i], k->ty[i], W_SHIN * 0.85f * s, W_SHIN * 0.7f * s, c);
}

static void draw_arm(const skel_t *k, int i, float s, uint16_t c)
{
    seg(k->shx, k->shy, k->ex[i], k->ey[i], W_UPARM * s, W_UPARM * 0.8f * s, c);
    seg(k->ex[i], k->ey[i], k->wx[i], k->wy[i], W_FOREARM * s, W_FOREARM * 0.85f * s, c);
    gfx_fill_circle(k->wx[i], k->wy[i], W_FOREARM * 0.6f * s, c);   /* fist */
}

static void draw_ribbon(const stick_ribbon_t *r, float s, uint16_t c, bool rainbow)
{
    if (!r || !r->init) {
        return;
    }
    static const uint16_t rb[RIBBON_N] = {RGB(235, 40, 40), RGB(255, 150, 0), RGB(255, 225, 40), RGB(60, 200, 90)};
    for (int i = 0; i + 1 < RIBBON_N; i++) {
        const float w = (2.8f - 0.5f * i) * s;
        gfx_line(r->x[i], r->y[i], r->x[i + 1], r->y[i + 1], fmaxf(1.2f, w), rainbow ? rb[i] : c);
    }
    gfx_fill_circle(r->x[0], r->y[0], 2.0f * s, rainbow ? rb[0] : c);
}

/* a cape from the shoulders, streaming back like the ribbon (behind everything) */
static void draw_cape(const skel_t *k, const stick_ribbon_t *r, float s)
{
    if (!r || !r->init) {
        return;
    }
    const int e = RIBBON_N - 1;
    const float xs[4] = {k->nx, r->x[1], r->x[e], k->shx};
    const float ys[4] = {k->ny, r->y[1] + 10.0f * s, r->y[e] + 30.0f * s, k->shy};
    gfx_fill_quad(xs, ys, RGB(185, 20, 40));
    gfx_line(k->nx, k->ny, k->shx, k->shy, 3.0f * s, RGB(120, 10, 25));
}

/* shades across the front of the face, a crown on top */
static void draw_head_gear(const skel_t *k, float s, uint8_t gear)
{
    const float a = k->head_ang;                       /* up through the crown */
    const float ux = sinf(a), uy = cosf(a);            /* up */
    const float fx = sinf(a - 1.5708f), fy = cosf(a - 1.5708f);   /* forward (the face) */
    const float R = HEAD_R * s;
    if (gear & STICK_GEAR_SHADES) {
        const float ex = k->headx + ux * R * 0.18f, ey = k->heady + uy * R * 0.18f;
        gfx_line(ex + fx * R * 0.15f, ey + fy * R * 0.15f, ex + fx * R * 1.02f, ey + fy * R * 1.02f, 3.4f * s, RGB(15, 15, 20));
        gfx_fill_circle(ex + fx * R * 0.75f + ux * 1.0f, ey + fy * R * 0.75f + uy * 1.0f, 0.9f * s, RGB(200, 230, 255));
    }
    if (gear & STICK_GEAR_CROWN) {
        const uint16_t gold = RGB(255, 200, 40);
        const float cx = k->headx + ux * R * 0.92f, cy = k->heady + uy * R * 0.92f;
        gfx_line(cx - fx * R * 0.7f, cy - fy * R * 0.7f, cx + fx * R * 0.7f, cy + fy * R * 0.7f, 3.0f * s, gold);
        for (int i = -1; i <= 1; i++) {
            const float bx = cx + fx * R * 0.6f * i, by = cy + fy * R * 0.6f * i;
            const float tx = bx + ux * R * 0.6f, ty = by + uy * R * 0.6f;
            gfx_line(bx, by, tx, ty, 2.2f * s, gold);
            gfx_fill_circle(tx, ty, 1.3f * s, RGB(255, 80, 80));
        }
    }
}

void stick_shadow(float x, float y_feet, float scale)
{
    gfx_fill_circle_alpha(x, y_feet + 2.0f * scale, 14.0f * scale, RGB(0, 0, 0), 70);
}

void stick_style(uint16_t band, const stick_ribbon_t *ribbon)
{
    s_st.band = band;
    s_st.ribbon = ribbon;
    s_st.me = false;
}

void stick_style_me(const stick_ribbon_t *ribbon)
{
    s_st.band = s_st.player_band;
    s_st.ribbon = ribbon;
    s_st.me = true;
}

void stick_draw_rot(float hx, float hy, float s, const stick_pose_t *p, float rot, uint16_t body, uint16_t head)
{
    skel_t k;
    solve(&k, hx, hy, s, p, rot);
    const uint16_t far = darker(body);
    const uint16_t band = s_st.band;
    const stick_ribbon_t *rib = s_st.ribbon;
    s_st.band = 0;   /* style applies to one figure only */
    s_st.ribbon = NULL;
    /* trophy gear: only on the figure in the player's own headband */
    const uint8_t gear = s_st.me ? s_st.player_gear : 0;   /* only on the player's own figure */
    s_st.me = false;

    if (gear & STICK_GEAR_CAPE) {
        draw_cape(&k, rib, s);
    }
    /* far side first, then torso, head, near side */
    draw_leg(&k, 0, s, far);
    draw_arm(&k, 0, s, far);
    if (band) {
        draw_ribbon(rib, s, darker(band), (gear & STICK_GEAR_RAINBOW) != 0);
    }
    seg(hx, hy, k.shx, k.shy, W_TORSO * 0.9f * s, W_TORSO * s, body);
    gfx_fill_circle(hx, hy, W_THIGH * 0.62f * s, body);             /* pelvis */
    seg(k.shx, k.shy, k.nx, k.ny, W_NECK * s, W_NECK * s, body);      /* neck */
    gfx_fill_circle(k.headx, k.heady, HEAD_R * s, head);
    if (band) {
        /* headband across the forehead */
        float ax, ay, bx, by;
        const float a = k.head_ang;   /* head axis, pointing up through the crown */
        const float cx = k.headx + sinf(a) * HEAD_R * 0.25f * s, cy = k.heady + cosf(a) * HEAD_R * 0.25f * s;
        limb_end(cx, cy, a + 1.5708f, HEAD_R * 0.95f * s, &ax, &ay);
        limb_end(cx, cy, a - 1.5708f, HEAD_R * 0.95f * s, &bx, &by);
        gfx_line(ax, ay, bx, by, 3.2f * s, band);
    }
    if (gear) {
        draw_head_gear(&k, s, gear);
    }
    draw_leg(&k, 1, s, body);
    draw_arm(&k, 1, s, body);
}

void stick_draw(float x, float y_feet, float s, const stick_pose_t *p, uint16_t body, uint16_t head)
{
    stick_draw_rot(x, y_feet - (THIGH + SHIN) * s * 0.96f + p->hip_dy * s, s, p, 0.0f, body, head);
}

void stick_draw_ghost(float hx, float hy, float s, const stick_pose_t *p, float rot, uint16_t col, uint8_t alpha)
{
    skel_t k;
    solve(&k, hx, hy, s, p, rot);
    /* dots along each bone: cheap translucent smear */
    const float px[][4] = {
        {hx, hy, k.shx, k.shy},
        {hx, hy, k.kx[0], k.ky[0]}, {k.kx[0], k.ky[0], k.fx[0], k.fy[0]},
        {hx, hy, k.kx[1], k.ky[1]}, {k.kx[1], k.ky[1], k.fx[1], k.fy[1]},
        {k.shx, k.shy, k.ex[0], k.ey[0]}, {k.ex[0], k.ey[0], k.wx[0], k.wy[0]},
        {k.shx, k.shy, k.ex[1], k.ey[1]}, {k.ex[1], k.ey[1], k.wx[1], k.wy[1]},
    };
    for (size_t i = 0; i < sizeof(px) / sizeof(px[0]); i++) {
        for (int j = 0; j <= 3; j++) {
            const float u = j / 3.0f;
            gfx_fill_circle_alpha(px[i][0] + (px[i][2] - px[i][0]) * u, px[i][1] + (px[i][3] - px[i][1]) * u,
                                  2.6f * s, col, alpha);
        }
    }
    gfx_fill_circle_alpha(k.headx, k.heady, HEAD_R * s, col, alpha);
}

/* ---------- ribbon physics ---------- */

static void ribbon_step(stick_ribbon_t *r, float ax, float ay, float s, float air_vx, float air_vy, float dt)
{
    const float L = 5.5f * s;
    if (!r->init) {
        for (int i = 0; i < RIBBON_N; i++) {
            r->x[i] = ax - i * L;
            r->y[i] = ay + i * L * 0.3f;
            r->vx[i] = r->vy[i] = 0.0f;
        }
        r->init = true;
    }
    if (dt <= 0.0f) {
        return;
    }
    dt = fminf(dt, 0.05f);
    r->x[0] = ax;
    r->y[0] = ay;
    for (int i = 1; i < RIBBON_N; i++) {
        /* drag towards the air flow + a little gravity + flutter */
        const float flutter = sinf((r->x[i] + r->y[i]) * 0.15f + i * 1.7f) * 60.0f;
        r->vx[i] += ((air_vx - r->vx[i]) * 9.0f) * dt;
        r->vy[i] += ((air_vy - r->vy[i]) * 9.0f + 260.0f + flutter) * dt;
        r->x[i] += r->vx[i] * dt;
        r->y[i] += r->vy[i] * dt;
    }
    /* keep the links their length (a couple of relaxation passes) */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 1; i < RIBBON_N; i++) {
            const float dx = r->x[i] - r->x[i - 1], dy = r->y[i] - r->y[i - 1];
            const float d = sqrtf(dx * dx + dy * dy) + 1e-4f;
            const float k = (d - L) / d;
            r->x[i] -= dx * k;
            r->y[i] -= dy * k;
        }
    }
}

void stick_ribbon_follow_rot(stick_ribbon_t *r, float hx, float hy, float s, const stick_pose_t *p, float rot,
                             float air_vx, float air_vy, float dt)
{
    skel_t k;
    solve(&k, hx, hy, s, p, rot);
    ribbon_step(r, k.knot_x, k.knot_y, s, air_vx, air_vy, dt);
}

void stick_ribbon_follow(stick_ribbon_t *r, float x, float y_feet, float s, const stick_pose_t *p,
                         float air_vx, float air_vy, float dt)
{
    stick_ribbon_follow_rot(r, x, y_feet - (THIGH + SHIN) * s * 0.96f + p->hip_dy * s, s, p, 0.0f, air_vx, air_vy, dt);
}

void stick_player_gear(uint8_t bits)
{
    s_st.player_gear = bits;
}

void stick_player_set(uint16_t body, uint16_t band)
{
    s_st.player_body = body;
    s_st.player_band = band;
}

uint16_t stick_player_body(void)
{
    return s_st.player_body;
}

uint16_t stick_player_band(void)
{
    return s_st.player_band;
}

/* ---------- hands & poses ---------- */

void stick_hand(float x, float y_feet, float s, const stick_pose_t *p, int side, float *hx, float *hy)
{
    skel_t k;
    solve(&k, x, y_feet - (THIGH + SHIN) * s * 0.96f + p->hip_dy * s, s, p, 0.0f);
    *hx = k.wx[side];
    *hy = k.wy[side];
}

void stick_pose_stand(stick_pose_t *p)
{
    memset(p, 0, sizeof(*p));
    p->sh[0] = 0.12f;
    p->sh[1] = -0.08f;
    p->elb[0] = p->elb[1] = 0.25f;   /* never dead straight */
    p->knee[0] = p->knee[1] = 0.08f;
}

void stick_pose_run(stick_pose_t *p, float ph, float k)
{
    memset(p, 0, sizeof(*p));
    const float swing = 0.30f + 0.55f * k;
    p->lean = 0.10f + 0.24f * k;
    p->head = -0.10f * k;   /* chin up a touch at speed */
    for (int i = 0; i < 2; i++) {
        const float q = ph + (i ? 3.14159265f : 0.0f);
        p->hip[i] = 0.12f + swing * sinf(q);
        /* the shin lags the thigh (phase - 0.6 rad): knee drives through first,
         * then the lower leg whips forward */
        p->knee[i] = 0.15f + (0.55f + 1.05f * k) * fmaxf(0.0f, cosf(q - 0.6f));
        /* arms oppose the same-side leg, elbows at ~80 degrees */
        p->sh[i] = 0.1f - 1.15f * swing * sinf(q);
        p->elb[i] = 1.35f;
    }
    /* pelvis bobs twice per stride: lowest just after each foot strike */
    p->hip_dy = -3.5f * fabsf(cosf(ph)) * (0.4f + 0.6f * k);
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
    p->elb[0] = p->elb[1] = 0.05f;
    p->hip_dy = 14.0f;
    p->head = -0.5f;     /* eyes down the track */
}

void stick_pose_victory(stick_pose_t *p, float t)
{
    stick_pose_stand(p);
    const float b = 0.15f * sinf(t * 9.0f);
    p->sh[0] = 2.75f + b;
    p->sh[1] = 2.55f - b;
    p->elb[0] = p->elb[1] = 0.25f;
    p->hip_dy = -4.0f * fabsf(sinf(t * 4.5f));
    p->head = -0.25f;    /* looking up at the crowd */
}

void stick_pose_dance(stick_pose_t *p, int dance, float t)
{
    switch (dance) {
    case DANCE_WINDMILL: {
        /* both arms whirl round, a little bounce */
        stick_pose_stand(p);
        const float a = t * 7.0f;
        p->sh[0] = a;
        p->sh[1] = a + 3.14159f;
        p->elb[0] = p->elb[1] = 0.15f;
        p->hip_dy = -3.0f * fabsf(sinf(t * 7.0f));
        p->lean = 0.1f * sinf(t * 3.5f);
        p->head = -0.2f;
        break;
    }
    case DANCE_JACKS: {
        /* jumping jacks: arms up and legs out, then down and together */
        stick_pose_stand(p);
        const float k = 0.5f + 0.5f * sinf(t * 8.0f);   /* 0 = together, 1 = out */
        p->sh[0] = 0.2f + 2.7f * k;
        p->sh[1] = -0.2f + 2.9f * k;
        p->elb[0] = p->elb[1] = 0.1f;
        p->hip[0] = -0.45f * k;
        p->hip[1] = 0.45f * k;
        p->knee[0] = p->knee[1] = 0.1f;
        p->hip_dy = -9.0f * k;
        break;
    }
    case DANCE_ROBOT: {
        /* stiff steps: arms snap between four positions, head ticks */
        stick_pose_stand(p);
        static const float arm[4][4] = {
            {1.57f, -1.57f, 0.0f, 1.57f}, {1.57f, 1.57f, -1.57f, 0.0f},
            {0.0f, 1.57f, 1.57f, -1.57f}, {-1.57f, 0.0f, 1.57f, 1.57f},
        };
        const int k = (int)(t * 4.0f) & 3;
        p->sh[0] = arm[k][0];
        p->elb[0] = arm[k][1] < 0.0f ? 0.0f : arm[k][1];
        p->sh[1] = arm[k][2];
        p->elb[1] = arm[k][3] < 0.0f ? 0.0f : arm[k][3];
        p->head = (k & 1) ? 0.25f : -0.25f;
        p->hip_dy = (k & 1) ? 2.0f : 0.0f;
        break;
    }
    default:
        stick_pose_victory(p, t);
        break;
    }
}

void stick_player_dance(int dance)
{
    s_st.player_dance = (uint8_t)(dance >= 0 && dance < DANCE_COUNT ? dance : 0);
}

void stick_pose_celebrate(stick_pose_t *p, float t)
{
    stick_pose_dance(p, s_st.player_dance, t);
}

void stick_pose_mix(stick_pose_t *o, const stick_pose_t *a, const stick_pose_t *b, float k)
{
    const float *pa = (const float *)a, *pb = (const float *)b;
    float *po = (float *)o;
    for (size_t i = 0; i < sizeof(*o) / sizeof(float); i++) {
        po[i] = pa[i] + (pb[i] - pa[i]) * k;
    }
}
