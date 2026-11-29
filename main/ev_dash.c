/*
 * Event 1: 100 M DASH — shake the board as fast as you can.
 *
 * Stride rate (direction reversals per second from motion.c) sets the target
 * speed; the runner accelerates towards it like a sprinter. Shaking during
 * "SET" is a false start (second one = disqualified).
 */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_random.h"
#include "esp_log.h"
#include "board.h"
#include "gfx.h"
#include "audio.h"
#include "motion.h"
#include "stickman.h"
#include "event.h"

static const char *TAG = "dash";

#define DIST      100.0f
#define PPM       26.0f          /* pixels per metre */
#define CAM_X     150.0f         /* screen x of the player */
#define V_TOP     11.8f          /* m/s ceiling */
#define RATE_K    10.0f          /* stride rate giving ~76% of V_TOP (Blues' 10/s run -> ~12 s) */
#define NRIVAL    3
#define TRACK_Y0  222
#define TRACK_Y1  446

#define C_SKY     RGB(110, 175, 235)
#define C_STAND   RGB(62, 66, 86)
#define C_TRACK   RGB(196, 84, 60)
#define C_TRACK_D RGB(176, 72, 52)
#define C_LINE    RGB(240, 240, 240)
#define C_GRASS   RGB(56, 142, 60)
#define C_WHITE   RGB(255, 255, 255)
#define C_BLACK   RGB(0, 0, 0)
#define C_YELLOW  RGB(255, 214, 60)
#define C_RED     RGB(229, 57, 53)
#define C_GREEN   RGB(102, 230, 120)
#define C_ORANGE  RGB(255, 140, 0)
#define C_DARK    RGB(10, 20, 40)
#define C_LBLUE   RGB(130, 200, 255)

typedef enum { PH_MARKS, PH_SET, PH_RUN, PH_DONE } phase_t;

typedef struct {
    float d, v, phase;
    float vmax, tau, react;   /* rivals only: analytic sprint profile */
    float fin;
    uint16_t col;
    int lane;
} runner_t;

static const float s_lane_feet[4] = {284, 334, 384, 434};
static const float s_lane_scale[4] = {0.80f, 0.86f, 0.93f, 1.0f};
#define ME_LANE 2

static struct {
    phase_t ph;
    float t;            /* time in phase */
    float set_hold;     /* random gun delay */
    float race_t;       /* since the gun */
    float react;        /* reaction time, <0 until first stride */
    uint32_t strides0;
    int false_starts;
    bool dq;
    float rate;
    runner_t me, rv[NRIVAL];
    float cam;
    float step_ph;      /* footstep sound phase tracker */
    const char *msg;
    float msg_t;
    uint16_t msg_col;
} D;

static inline float frand(void)
{
    return (esp_random() & 0xFFFF) / 65535.0f;
}

static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline uint32_t hash(int k)
{
    uint32_t h = (uint32_t)k * 2654435761u;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    return h;
}

static inline float sx_of(float d)
{
    return CAM_X + (d - D.cam) * PPM;
}

static void msg(const char *m, uint16_t c, float t)
{
    D.msg = m;
    D.msg_col = c;
    D.msg_t = t;
}

/* Sprinter distance at time t for a profile with top speed vm and time constant tau. */
static float profile_d(float vm, float tau, float t)
{
    return t <= 0.0f ? 0.0f : vm * (t - tau * (1.0f - expf(-t / tau)));
}

static void setup_rivals(void)
{
    /* Target times spread around a decent club runner; one fast, one mid, one slow. */
    const float targets[NRIVAL] = {11.2f, 12.3f, 13.6f};
    const uint16_t cols[NRIVAL] = {RGB(229, 57, 53), RGB(60, 140, 255), RGB(70, 200, 110)};
    const int lanes[NRIVAL] = {0, 1, 3};
    for (int i = 0; i < NRIVAL; i++) {
        runner_t *r = &D.rv[i];
        memset(r, 0, sizeof(*r));
        const float T = targets[i] + (frand() - 0.5f) * 0.6f;
        r->react = 0.14f + frand() * 0.08f;
        r->tau = 1.1f;
        r->vmax = DIST / ((T - r->react) - r->tau * (1.0f - expf(-(T - r->react) / r->tau)));
        r->fin = -1.0f;
        r->col = cols[i];
        r->lane = lanes[i];
        r->phase = frand() * 6.28f;
    }
}

static void to_marks(void)
{
    D.ph = PH_MARKS;
    D.t = 0.0f;
    D.race_t = 0.0f;
    D.react = -1.0f;
    memset(&D.me, 0, sizeof(D.me));
    D.me.fin = -1.0f;
    D.me.lane = ME_LANE;
    D.me.col = C_YELLOW;
    D.cam = 0.0f;
    setup_rivals();
    msg("ON YOUR MARKS", C_WHITE, 1.4f);
    audio_tone(660.0f, 660.0f, 90, 0.35f);
}

static void start(void)
{
    memset(&D, 0, sizeof(D));
    motion_reset();
    to_marks();
    audio_set_water_level(0.0f);
}

static void advance_runner_anim(runner_t *r, float dt)
{
    const float cycle = 1.6f + 0.26f * r->v;          /* metres per full stride cycle */
    r->phase += 6.2832f * (r->v / cycle) * dt;
}

static bool update(float dt, const ev_input_t *in)
{
    D.t += dt;
    if (D.msg_t > 0.0f) {
        D.msg_t -= dt;
    }
    D.rate = motion_shake_rate();

    switch (D.ph) {
    case PH_MARKS:
        if (D.t > 1.4f) {
            D.ph = PH_SET;
            D.t = 0.0f;
            D.set_hold = 1.0f + frand() * 1.3f;
            msg("SET", C_YELLOW, 10.0f);
            audio_tone(880.0f, 880.0f, 90, 0.35f);
            D.strides0 = motion_stride_count();
        }
        break;

    case PH_SET:
        /* Give the player 0.3 s to settle, then any running shake is a false start. */
        if (D.t > 0.3f && motion_stride_count() - D.strides0 >= 3) {
            D.false_starts++;
            board_vibrate(220);
            audio_tone(240.0f, 120.0f, 260, 0.7f);
            if (D.false_starts >= 2) {
                D.dq = true;
                D.ph = PH_DONE;
                D.t = 0.0f;
                msg("DISQUALIFIED", C_RED, 99.0f);
            } else {
                msg("FALSE START!", C_RED, 1.4f);
                D.ph = PH_MARKS;
                D.t = -0.6f;   /* a little longer pause before re-marking */
            }
            break;
        }
        D.strides0 = D.t <= 0.3f ? motion_stride_count() : D.strides0;
        if (D.t >= D.set_hold) {
            D.ph = PH_RUN;
            D.t = 0.0f;
            D.race_t = 0.0f;
            D.strides0 = motion_stride_count();
            msg("GO!", C_GREEN, 0.8f);
            audio_tone(1500.0f, 180.0f, 110, 0.9f);   /* the gun */
            board_vibrate(120);
            audio_set_water_level(0.25f);             /* crowd roar */
        }
        break;

    case PH_RUN:
    case PH_DONE: {
        if (D.ph == PH_RUN) {
            D.race_t += dt;
        }
        /* Player speed from stride rate. */
        runner_t *m = &D.me;
        if (D.ph == PH_RUN && !D.dq) {
            if (D.react < 0.0f && motion_stride_count() - D.strides0 >= 2) {
                D.react = D.race_t;
            }
            const float vt = V_TOP * tanhf(D.rate / RATE_K);
            const float dv = clampf((vt - m->v) * 2.2f, -3.5f, 7.0f);
            m->v = fmaxf(0.0f, m->v + dv * dt);
        } else {
            m->v = fmaxf(0.0f, m->v - 4.0f * dt);   /* jog it out after the line */
        }
        m->d += m->v * dt;
        advance_runner_anim(m, dt);

        /* Footsteps: a soft tick every half stride cycle. */
        if (m->v > 1.0f && floorf(m->phase / 3.14159f) != floorf(D.step_ph / 3.14159f)) {
            audio_tone(140.0f + 6.0f * m->v, 90.0f, 22, 0.18f);
        }
        D.step_ph = m->phase;

        if (D.ph == PH_RUN && m->fin < 0.0f && m->d >= DIST) {
            m->fin = D.race_t;
            D.ph = PH_DONE;
            D.t = 0.0f;
            audio_play(SND_HORN, 0.45f);
            board_vibrate(250);
            ESP_LOGI(TAG, "finish %.2f s, reaction %.2f", m->fin, D.react);
        }

        for (int i = 0; i < NRIVAL; i++) {
            runner_t *r = &D.rv[i];
            const float t = (D.ph == PH_RUN ? D.race_t : (D.me.fin >= 0 ? D.race_t : 0.0f)) - r->react;
            if (r->fin < 0.0f) {
                const float nd = profile_d(r->vmax, r->tau, t);
                r->v = dt > 0.0f ? (nd - r->d) / dt : 0.0f;
                r->d = nd;
                if (r->d >= DIST) {
                    r->fin = D.race_t;
                }
            } else {
                r->v = fmaxf(0.0f, r->v - 4.0f * dt);
                r->d += r->v * dt;
            }
            advance_runner_anim(r, dt);
        }
        /* Rivals keep their clock running until the player is done too. */
        if (D.ph == PH_DONE && D.me.fin >= 0.0f) {
            D.race_t += dt;
        }
        D.cam = m->d;

        if (D.ph == PH_DONE) {
            audio_set_water_level(0.15f);
            if (D.t > 1.0f && (in->tap || in->btn_ai || in->btn_boot)) {
                audio_set_water_level(0.0f);
                return true;
            }
            if (D.t > 4.0f) {
                audio_set_water_level(0.0f);
                return true;
            }
        }
        break;
    }
    }
    return false;
}

/* ---------- rendering ---------- */

static bool rows_visible(int y0, int y1)
{
    return y1 > gfx_clip_y0() && y0 < gfx_clip_y1();
}

static void draw_stadium(void)
{
    gfx_fill_rect(0, 0, LCD_W, 118, C_SKY);
    if (rows_visible(0, 118)) {
        gfx_fill_circle(410, 46, 22, RGB(255, 236, 150));
    }

    /* Stands with crowd, parallax 0.5 */
    gfx_fill_rect(0, 118, LCD_W, 88, C_STAND);
    if (rows_visible(118, 206)) {
        static const uint16_t cc[] = {
            RGB(229, 57, 53), RGB(255, 214, 60), RGB(240, 240, 240), RGB(60, 140, 255),
            RGB(255, 140, 0), RGB(70, 200, 110), RGB(200, 90, 240)
        };
        const float off = D.cam * PPM * 0.5f;
        const bool excited = D.ph == PH_RUN || D.ph == PH_DONE;
        for (int row = 0; row < 4; row++) {
            const int y = 130 + row * 20;
            const int k0 = (int)floorf(off / 10.0f) - 1;
            for (int k = k0; k < k0 + 52; k++) {
                const uint32_t h = hash(k * 7 + row * 131);
                const float x = k * 10.0f - off + (row & 1) * 5.0f;
                const float bob = excited ? sinf(D.t * 11.0f + (float)(h & 15)) * 2.5f : 0.0f;
                gfx_fill_circle(x, y + bob, 4.0f, cc[h % 7]);
            }
        }
    }

    /* Ad boards at the track edge, moving with the track */
    if (rows_visible(206, 222)) {
        const float off = D.cam * PPM;
        const int k0 = (int)floorf(off / 120.0f) - 1;
        for (int k = k0; k < k0 + 6; k++) {
            const float x = k * 120.0f - off;
            gfx_fill_rect((int)x, 206, 118, 16, (k & 1) ? RGB(20, 60, 140) : RGB(200, 30, 40));
            gfx_text((int)x + 8, 210, (k & 1) ? "STICKMAN" : "DECATHLON", 1, C_WHITE);
        }
    }
}

static void draw_track(void)
{
    gfx_fill_rect(0, TRACK_Y0, LCD_W, TRACK_Y1 - TRACK_Y0, C_TRACK);
    for (int i = 0; i <= 4; i++) {
        gfx_fill_rect(0, 244 + i * 50 - 1, LCD_W, 2, C_LINE);
    }
    gfx_fill_rect(0, TRACK_Y1, LCD_W, LCD_H - TRACK_Y1, C_GRASS);

    /* 10 m marks */
    for (int m = 10; m < (int)DIST; m += 10) {
        const float x = sx_of((float)m);
        if (x < -40 || x > LCD_W + 40) {
            continue;
        }
        gfx_fill_rect((int)x - 1, 244, 2, 200, C_TRACK_D);
        char buf[8];
        snprintf(buf, sizeof(buf), "%d", m);
        gfx_text((int)x - gfx_text_width(buf, 2) / 2, 456, buf, 2, C_WHITE);
    }

    /* Start line */
    const float xs = sx_of(0.0f);
    if (xs > -10 && xs < LCD_W + 10) {
        gfx_fill_rect((int)xs - 2, 244, 4, 200, C_LINE);
    }

    /* Finish line: checkered band + gantry */
    const float xf = sx_of(DIST);
    if (xf > -60 && xf < LCD_W + 60) {
        for (int r = 0; r < 25; r++) {
            for (int c = 0; c < 2; c++) {
                gfx_fill_rect((int)xf - 8 + c * 8, 244 + r * 8, 8, 8, ((r + c) & 1) ? C_BLACK : C_WHITE);
            }
        }
        gfx_fill_rect((int)xf + 12, 150, 6, 94, RGB(90, 90, 100));
        gfx_fill_rect((int)xf - 60, 150, 78, 22, C_DARK);
        gfx_text((int)xf - 54, 154, "FINISH", 2, C_YELLOW);
    }
}

static void draw_runner(const runner_t *r, bool me)
{
    const float x = sx_of(r->d);
    const float s = s_lane_scale[r->lane];
    const float y = s_lane_feet[r->lane];
    if (x < -50 || x > LCD_W + 50 || !rows_visible((int)(y - 110 * s), (int)(y + 10))) {
        return;
    }
    stick_pose_t p;
    if (D.ph == PH_MARKS || (D.ph == PH_DONE && D.dq && me)) {
        stick_pose_stand(&p);
    } else if (D.ph == PH_SET) {
        stick_pose_set(&p);
    } else if (r->v < 0.6f && (r->fin >= 0.0f || (me && D.me.fin >= 0.0f))) {
        stick_pose_victory(&p, D.t);
    } else {
        stick_pose_run(&p, r->phase, clampf(r->v / V_TOP, 0.0f, 1.0f));
    }
    stick_shadow(x, y, s);
    stick_draw(x, y, s, &p, r->col, me ? C_WHITE : r->col);
    if (me && D.ph != PH_RUN) {
        gfx_text_c((int)x, (int)(y - 118 * s), "YOU", 2, C_YELLOW);
    }
}

static void draw_hud(void)
{
    char buf[32];
    if (!rows_visible(0, 118)) {
        /* the HUD lives over the sky, except the centre message */
    } else {
        const float t = D.me.fin >= 0.0f ? D.me.fin : D.race_t;
        snprintf(buf, sizeof(buf), "%.2f", t);
        gfx_text_c(80, 12, buf, 4, C_WHITE);
        gfx_text(LCD_W - 16 - gfx_text_width("100 M", 2), 14, "100 M", 2, C_WHITE);

        /* Shake meter */
        const int mx = 16, my = 54, mw = 300, mh = 14;
        gfx_fill_rect(mx - 2, my - 2, mw + 4, mh + 4, C_DARK);
        const float k = clampf(D.rate / 20.0f, 0.0f, 1.0f);
        const uint16_t mc = k > 0.7f ? C_GREEN : (k > 0.4f ? C_YELLOW : C_ORANGE);
        gfx_fill_rect(mx, my, (int)(mw * k), mh, mc);
        snprintf(buf, sizeof(buf), "%.1f M/S", D.me.v);
        gfx_text(330, 54, buf, 2, C_WHITE);

        /* Mini map */
        gfx_fill_rect(16, 92, 448, 3, C_DARK);
        for (int i = 0; i < NRIVAL; i++) {
            gfx_fill_circle(16 + 448 * clampf(D.rv[i].d / DIST, 0, 1), 93, 5, D.rv[i].col);
        }
        gfx_fill_circle(16 + 448 * clampf(D.me.d / DIST, 0, 1), 93, 6, C_YELLOW);

        if (D.ph == PH_RUN && D.rate < 6.0f && ((int)(D.race_t * 4) & 1)) {
            gfx_text(330, 74, "SHAKE!", 2, C_ORANGE);
        }
    }

    if (D.msg && D.msg_t > 0.0f) {
        gfx_text_c(240, 152, D.msg, D.msg[0] == 'O' ? 3 : 5, D.msg_col);
    }
    if (D.ph == PH_DONE && D.me.fin >= 0.0f) {
        snprintf(buf, sizeof(buf), "%.2f S", D.me.fin);
        gfx_text_c(240, 140, buf, 5, C_YELLOW);
        if (D.react >= 0.0f) {
            snprintf(buf, sizeof(buf), "REACTION %.2f", D.react);
            gfx_text_c(240, 186, buf, 2, C_WHITE);
        }
    }
    if (D.ph == PH_SET && D.false_starts == 1) {
        gfx_text_c(240, 190, "ONE MORE = DQ", 2, C_ORANGE);
    }
}

static void render(void)
{
    draw_stadium();
    draw_track();
    /* far lanes first so nearer runners overlap them */
    for (int lane = 0; lane < 4; lane++) {
        if (lane == ME_LANE) {
            draw_runner(&D.me, true);
        }
        for (int i = 0; i < NRIVAL; i++) {
            if (D.rv[i].lane == lane) {
                draw_runner(&D.rv[i], false);
            }
        }
    }
    draw_hud();
}

static float result(void)
{
    return D.dq ? -1.0f : D.me.fin;
}

const event_def_t ev_dash100 = {
    .name = "100 M DASH",
    .how = {"SHAKE THE BOARD", "AS FAST AS YOU CAN", "STAY STILL ON SET", NULL},
    .lower_better = true,
    .unit = "S",
    .pts_zero = 22.0f,
    .pts_ref = 10.6f,
    .start = start,
    .update = update,
    .render = render,
    .result = result,
};
