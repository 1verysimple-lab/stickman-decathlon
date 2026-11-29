/*
 * Track events on one engine: 100 M DASH, 400 M and 110 M HURDLES.
 *
 * Shake the board to run: stride rate (direction reversals/s from motion.c)
 * sets the target speed and the runner accelerates towards it. Shaking during
 * "SET" is a false start (the second one disqualifies).
 *   400 m:   stamina — running above cruising pace drains it, and an empty
 *            tank caps your top speed. Pace yourself.
 *   Hurdles: flick the board UP to hop each hurdle. No hop = crash (big speed
 *            loss), hopping too early clips it.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "board.h"
#include "gfx.h"
#include "audio.h"
#include "motion.h"
#include "stickman.h"
#include "event.h"
#include "arena.h"

static const char *TAG = "track";

typedef struct {
    const char *title;
    float dist;
    float vtop, rate_k;
    float ppm;
    int mark_every;          /* distance numbers on the infield */
    bool stamina;
    bool tilt_run;           /* rhythm tilting (kayak-style) instead of shaking */
    int hurdles;
    float hurdle0, hurdle_gap;
    float rival_t[3];
} run_cfg_t;

static const run_cfg_t CFG_100 = {
    .title = "100 M", .dist = 100.0f, .vtop = 11.8f, .rate_k = 10.0f, .ppm = 26.0f, .mark_every = 10,
    .rival_t = {11.2f, 12.3f, 13.6f},
};
static const run_cfg_t CFG_400 = {
    .title = "400 M", .dist = 400.0f, .vtop = 10.0f, .rate_k = 10.0f, .ppm = 20.0f, .mark_every = 50,
    .stamina = true, .tilt_run = true, .rival_t = {52.0f, 56.0f, 61.0f},
};
static const run_cfg_t CFG_HURDLES = {
    .title = "110 M H", .dist = 110.0f, .vtop = 10.8f, .rate_k = 10.0f, .ppm = 26.0f, .mark_every = 10,
    .tilt_run = true, .hurdles = 10, .hurdle0 = 13.72f, .hurdle_gap = 9.14f, .rival_t = {14.6f, 15.8f, 17.2f},
};

#define CAM_X     150.0f
#define NRIVAL    3
#define TRACK_Y0  222
#define TRACK_Y1  446
#define MAX_HURDLES 10
#define frand  arena_frand
#define clampf arena_clampf

typedef enum { PH_MARKS, PH_SET, PH_RUN, PH_DONE } phase_t;

typedef struct {
    float d, v, phase;
    float vmax, tau, react;   /* rivals: analytic race profile */
    float fin;
    uint16_t col;
    int lane;
    float hop_t;              /* time since a hurdle hop started (<0 = not hopping) */
} runner_t;

static const float s_lane_feet[4] = {284, 334, 384, 434};
static const float s_lane_scale[4] = {0.80f, 0.86f, 0.93f, 1.0f};
#define ME_LANE 2

static struct {
    const run_cfg_t *c;
    phase_t ph;
    float t;
    float set_hold;
    float race_t;
    float react;
    uint32_t strides0;
    int false_starts;
    bool dq;
    float rate;
    float stamina;            /* 400 m: 0..1 */
    float up_ema;             /* hurdles: typical upward g while running */
    int next_hurdle;
    bool knocked[MAX_HURDLES];
    int crashes;
    cue_approach_t appr;      /* beeps towards the next hurdle */
    int cued_hurdle;          /* last hurdle we've said "flick" for */
    float hb_t;               /* 400 m: heartbeat timer when tired */
    tiltrun_t tr;             /* rhythm tilting state (400 m, hurdles) */
    runner_t me, rv[NRIVAL];
    float cam;
    float step_ph;
    const char *msg;
    float msg_t;
    uint16_t msg_col;
} D;

static inline float sx_of(float d)
{
    return CAM_X + (d - D.cam) * D.c->ppm;
}

static inline float hurdle_d(int i)
{
    return D.c->hurdle0 + i * D.c->hurdle_gap;
}

static void msg(const char *m, uint16_t c, float t)
{
    D.msg = m;
    D.msg_col = c;
    D.msg_t = t;
}

static float profile_d(float vm, float tau, float t)
{
    return t <= 0.0f ? 0.0f : vm * (t - tau * (1.0f - expf(-t / tau)));
}

static void setup_rivals(void)
{
    const uint16_t cols[NRIVAL] = {RGB(229, 57, 53), RGB(60, 140, 255), RGB(70, 200, 110)};
    const int lanes[NRIVAL] = {0, 1, 3};
    for (int i = 0; i < NRIVAL; i++) {
        runner_t *r = &D.rv[i];
        memset(r, 0, sizeof(*r));
        const float T = D.c->rival_t[i] * (1.0f + (frand() - 0.5f) * 0.05f);
        r->react = 0.14f + frand() * 0.08f;
        r->tau = 1.1f;
        const float tt = T - r->react;
        r->vmax = D.c->dist / (tt - r->tau * (1.0f - expf(-tt / r->tau)));
        r->fin = -1.0f;
        r->col = cols[i];
        r->lane = lanes[i];
        r->phase = frand() * 6.28f;
        r->hop_t = -1.0f;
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
    D.me.hop_t = -1.0f;
    D.cam = 0.0f;
    D.stamina = 1.0f;
    D.up_ema = 0.6f;
    D.next_hurdle = 0;
    D.crashes = 0;
    D.cued_hurdle = -1;
    D.hb_t = 0.0f;
    memset(D.knocked, 0, sizeof(D.knocked));
    setup_rivals();
    msg("ON YOUR MARKS", C_WHITE, 1.4f);
    audio_tone(660.0f, 660.0f, 90, 0.35f);
}

static void start_with(const run_cfg_t *c)
{
    memset(&D, 0, sizeof(D));
    D.c = c;
    motion_reset();
    to_marks();
    audio_set_water_level(0.0f);
}

static void start_100(void) { start_with(&CFG_100); }
static void start_400(void) { start_with(&CFG_400); }
static void start_hurdles(void) { start_with(&CFG_HURDLES); }

static void advance_anim(runner_t *r, float dt)
{
    const float cycle = 1.6f + 0.26f * r->v;
    r->phase += 6.2832f * (r->v / cycle) * dt;
    if (r->hop_t >= 0.0f) {
        r->hop_t += dt;
        if (r->hop_t > 0.45f) {
            r->hop_t = -1.0f;
        }
    }
}

/* Hurdles: the player's hop / crash logic, run every frame while racing. */
static void hurdle_logic(float up)
{
    runner_t *m = &D.me;
    if (D.next_hurdle >= D.c->hurdles) {
        return;
    }
    const float ahead = hurdle_d(D.next_hurdle) - m->d;
    const bool flick = up > fmaxf(1.5f, 1.7f * D.up_ema);
    if (flick && ahead < 3.2f && ahead > -0.2f && m->hop_t < 0.0f) {
        m->hop_t = 0.0f;
        if (ahead > 2.6f) {
            m->v *= 0.75f;   /* took off too early: trail leg clips it */
            D.knocked[D.next_hurdle] = true;
            msg("CLIPPED!", C_ORANGE, 0.7f);
            audio_tone(300.0f, 180.0f, 90, 0.5f);
        } else {
            msg("HOP!", C_GREEN, 0.4f);
            audio_tone(600.0f, 900.0f, 60, 0.3f);
        }
        board_vibrate(30);
        D.next_hurdle++;
    } else {
        if (!flick) {
            D.up_ema += (up - D.up_ema) * 0.12f;
        }
        if (ahead < -0.2f) {
            /* ran straight into it */
            m->v *= 0.45f;
            D.knocked[D.next_hurdle] = true;
            D.crashes++;
            msg("CRASH!", C_RED, 0.8f);
            audio_tone(200.0f, 80.0f, 200, 0.7f);
            board_haptic_rumble(220, 1.0f);
            D.next_hurdle++;
        }
    }
}

static bool update(float dt, const ev_input_t *in)
{
    D.t += dt;
    if (D.msg_t > 0.0f) {
        D.msg_t -= dt;
    }
    D.rate = motion_shake_rate();
    float dyn, up;
    motion_take_peaks(&dyn, &up);

    switch (D.ph) {
    case PH_MARKS:
        if (D.t > 1.4f) {
            D.ph = PH_SET;
            D.t = 0.0f;
            D.set_hold = 1.0f + frand() * 1.3f;
            msg("SET", C_YELLOW, 10.0f);
            audio_tone(880.0f, 880.0f, 90, 0.35f);
            D.strides0 = motion_stride_count();
            tiltrun_reset(&D.tr);   /* this hold is neutral */
        }
        break;

    case PH_SET: {
        bool jumped;
        if (D.c->tilt_run) {
            if (D.t <= 0.3f) {
                tiltrun_reset(&D.tr);   /* settle */
            }
            jumped = D.t > 0.3f && fabsf(motion_roll() - D.tr.center) > TILTRUN_TH * 1.2f;
        } else {
            jumped = D.t > 0.3f && motion_stride_count() - D.strides0 >= 3;
        }
        if (jumped) {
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
                D.t = -0.6f;
            }
            break;
        }
        if (D.t <= 0.3f) {
            D.strides0 = motion_stride_count();
        }
        if (D.t >= D.set_hold) {
            D.ph = PH_RUN;
            D.t = 0.0f;
            D.race_t = 0.0f;
            D.strides0 = motion_stride_count();
            msg("GO!", C_GREEN, 0.8f);
            audio_tone(1500.0f, 180.0f, 110, 0.9f);
            board_vibrate(120);
            audio_set_water_level(0.25f);
        }
        break;
    }

    case PH_RUN:
    case PH_DONE: {
        if (D.ph == PH_RUN) {
            D.race_t += dt;
        }
        runner_t *m = &D.me;
        if (D.ph == PH_RUN && !D.dq) {
            if (D.react < 0.0f && (D.c->tilt_run ? D.tr.strides >= 1 : motion_stride_count() - D.strides0 >= 2)) {
                D.react = D.race_t;
            }
            float vtop = D.c->vtop;
            if (D.c->stamina) {
                /* above ~7.2 m/s burns the tank; easy running refills a little */
                D.stamina = clampf(D.stamina - fmaxf(0.0f, m->v - 7.2f) * 0.055f * dt
                                   + (m->v < 6.5f ? 0.02f * dt : 0.0f), 0.0f, 1.0f);
                vtop *= 0.68f + 0.32f * D.stamina;
            }
            if (D.c->tilt_run) {
                m->v = tiltrun_update(&D.tr, m->v, vtop, dt);
            } else {
                const float vt = vtop * tanhf(D.rate / D.c->rate_k);
                const float dv = clampf((vt - m->v) * 2.2f, -3.5f, 7.0f);
                m->v = fmaxf(0.0f, m->v + dv * dt);
            }
            if (D.c->hurdles) {
                hurdle_logic(up);
                /* Eyes-free: beeps speed up towards each hurdle, then "FLICK"
                 * early enough that your reaction lands you in the hop window. */
                if (D.next_hurdle < D.c->hurdles) {
                    const float ahead = hurdle_d(D.next_hurdle) - m->d;
                    const float cue_at = 1.4f + 0.25f * m->v;
                    cue_approach(&D.appr, ahead - cue_at, 6.0f, dt);
                    if (ahead <= cue_at && D.cued_hurdle != D.next_hurdle) {
                        D.cued_hurdle = D.next_hurdle;
                        cue(CUE_FLICK);
                    }
                }
            }
            if (D.c->stamina && D.stamina < 0.25f) {
                D.hb_t -= dt;
                if (D.hb_t <= 0.0f) {
                    D.hb_t = 0.9f;
                    cue(CUE_HEARTBEAT);
                }
            }
        } else {
            m->v = fmaxf(0.0f, m->v - 4.0f * dt);
        }
        m->d += m->v * dt;
        advance_anim(m, dt);

        /* footsteps (tilt running already ticks on every stride) */
        if (!D.c->tilt_run && m->v > 1.0f && floorf(m->phase / 3.14159f) != floorf(D.step_ph / 3.14159f)) {
            audio_tone(140.0f + 6.0f * m->v, 90.0f, 22, 0.18f);
        }
        D.step_ph = m->phase;

        if (D.ph == PH_RUN && m->fin < 0.0f && m->d >= D.c->dist) {
            m->fin = D.race_t;
            D.ph = PH_DONE;
            D.t = 0.0f;
            audio_play(SND_HORN, 0.45f);
            board_vibrate(250);
            ESP_LOGI(TAG, "%s finish %.2f s (reaction %.2f, crashes %d)", D.c->title, m->fin, D.react, D.crashes);
        }

        for (int i = 0; i < NRIVAL; i++) {
            runner_t *r = &D.rv[i];
            const float t = D.race_t - r->react;
            if (r->fin < 0.0f) {
                const float nd = profile_d(r->vmax, r->tau, t);
                r->v = dt > 0.0f ? (nd - r->d) / dt : 0.0f;
                r->d = nd;
                if (r->d >= D.c->dist) {
                    r->fin = D.race_t;
                }
            } else {
                r->v = fmaxf(0.0f, r->v - 4.0f * dt);
                r->d += r->v * dt;
            }
            /* rivals hop hurdles on autopilot */
            if (D.c->hurdles && r->hop_t < 0.0f) {
                for (int h = 0; h < D.c->hurdles; h++) {
                    const float a = hurdle_d(h) - r->d;
                    if (a > 0.6f && a < 1.0f) {
                        r->hop_t = 0.0f;
                    }
                }
            }
            advance_anim(r, dt);
        }
        if (D.ph == PH_DONE && D.me.fin >= 0.0f) {
            D.race_t += dt;
        }
        D.cam = m->d;

        if (D.ph == PH_DONE) {
            audio_set_water_level(0.15f);
            if ((D.t > 1.0f && (in->tap || in->btn_ai || in->btn_boot)) || D.t > 4.0f) {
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

static void draw_track(void)
{
    char buf[16];
    gfx_fill_rect(0, TRACK_Y0, LCD_W, TRACK_Y1 - TRACK_Y0, C_TRACK);
    for (int i = 0; i <= 4; i++) {
        gfx_fill_rect(0, 244 + i * 50 - 1, LCD_W, 2, C_LINE);
    }
    gfx_fill_rect(0, TRACK_Y1, LCD_W, LCD_H - TRACK_Y1, C_GRASS);

    for (int m = D.c->mark_every; m < (int)D.c->dist; m += D.c->mark_every) {
        const float x = sx_of((float)m);
        if (x < -40 || x > LCD_W + 40) {
            continue;
        }
        gfx_fill_rect((int)x - 1, 244, 2, 200, C_TRACK_D);
        snprintf(buf, sizeof(buf), "%d", m);
        gfx_text((int)x - gfx_text_width(buf, 2) / 2, 456, buf, 2, C_WHITE);
    }

    const float xs = sx_of(0.0f);
    if (xs > -10 && xs < LCD_W + 10) {
        gfx_fill_rect((int)xs - 2, 244, 4, 200, C_LINE);
    }
    const float xf = sx_of(D.c->dist);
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

/* One hurdle in each lane at distance d. */
static void draw_hurdles_at(int h, int lane)
{
    const float x = sx_of(hurdle_d(h));
    if (x < -30 || x > LCD_W + 30) {
        return;
    }
    const float s = s_lane_scale[lane];
    const float y = s_lane_feet[lane];
    const bool down = lane == ME_LANE && D.knocked[h];
    if (down) {
        gfx_line(x - 10 * s, y - 2, x + 18 * s, y - 6, 4 * s, C_WHITE);   /* flattened */
    } else {
        gfx_fill_rect((int)(x - 1), (int)(y - 34 * s), 3, (int)(34 * s), RGB(60, 60, 70));
        gfx_fill_rect((int)(x - 4), (int)(y - 38 * s), 8, (int)(8 * s), C_WHITE);
        gfx_fill_rect((int)(x - 4), (int)(y - 34 * s), 8, (int)(3 * s), C_BLACK);
    }
}

static void draw_runner(const runner_t *r, bool me)
{
    const float x = sx_of(r->d);
    const float s = s_lane_scale[r->lane];
    float y = s_lane_feet[r->lane];
    if (x < -50 || x > LCD_W + 50 || !arena_rows((int)(y - 140 * s), (int)(y + 10))) {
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
        stick_pose_run(&p, r->phase, clampf(r->v / D.c->vtop, 0.0f, 1.0f));
    }
    float lift = 0.0f;
    if (r->hop_t >= 0.0f) {
        const float u = r->hop_t / 0.45f;
        lift = sinf(u * 3.14159f) * 34.0f * s;
        p.hip[1] = 1.4f;      /* lead leg out straight */
        p.knee[1] = 0.1f;
        p.hip[0] = -0.3f;     /* trail leg tucked */
        p.knee[0] = 1.6f;
        p.lean = 0.45f;
    }
    stick_shadow(x, y, s);
    stick_draw(x, y - lift, s, &p, r->col, me ? C_WHITE : r->col);
    if (me && D.ph != PH_RUN) {
        gfx_text_c((int)x, (int)(y - 118 * s), "YOU", 2, C_YELLOW);
    }
}

static void draw_hud(void)
{
    char buf[32];
    if (arena_rows(0, 118)) {
        const float t = D.me.fin >= 0.0f ? D.me.fin : D.race_t;
        snprintf(buf, sizeof(buf), "%.2f", t);
        gfx_text_c(80, 12, buf, 4, C_WHITE);
        gfx_text(LCD_W - 16 - gfx_text_width(D.c->title, 2), 14, D.c->title, 2, C_WHITE);

        if (D.c->tilt_run) {
            tiltrun_meter(&D.tr, 16, 54);
        } else {
            arena_shake_meter(16, 54, D.rate, D.me.v);
        }

        if (D.c->stamina) {
            gfx_text(330, 34, "ENERGY", 1, C_WHITE);
            gfx_fill_rect(370, 32, 94, 10, C_DARK);
            gfx_fill_rect(370, 32, (int)(94 * D.stamina), 10,
                          D.stamina > 0.5f ? C_GREEN : (D.stamina > 0.2f ? C_YELLOW : C_RED));
        }

        gfx_fill_rect(16, 92, 448, 3, C_DARK);
        for (int i = 0; i < NRIVAL; i++) {
            gfx_fill_circle(16 + 448 * clampf(D.rv[i].d / D.c->dist, 0, 1), 93, 5, D.rv[i].col);
        }
        gfx_fill_circle(16 + 448 * clampf(D.me.d / D.c->dist, 0, 1), 93, 6, C_YELLOW);

        if (D.ph == PH_RUN && !D.c->tilt_run && D.rate < 6.0f && ((int)(D.race_t * 4) & 1)) {
            gfx_text(330, 74, "SHAKE!", 2, C_ORANGE);
        }
    }

    if (D.msg && D.msg_t > 0.0f) {
        gfx_text_c(240, 152, D.msg, D.msg[0] == 'O' ? 3 : 5, D.msg_col);
    }
    if (D.ph == PH_RUN && D.c->hurdles && D.next_hurdle < D.c->hurdles) {
        const float ahead = hurdle_d(D.next_hurdle) - D.me.d;
        if (ahead < 2.6f && ahead > 0.0f && D.me.hop_t < 0.0f) {
            gfx_text_c(240, 196, "FLICK UP!", 3, C_ORANGE);
        }
    }
    if (D.ph == PH_RUN && D.c->stamina && D.stamina < 0.2f && ((int)(D.race_t * 3) & 1)) {
        gfx_text_c(240, 196, "TIRED!", 3, C_RED);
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
    arena_stadium(D.cam * D.c->ppm, D.ph == PH_RUN || D.ph == PH_DONE, D.t);
    draw_track();
    for (int lane = 0; lane < 4; lane++) {
        for (int h = 0; h < D.c->hurdles; h++) {
            draw_hurdles_at(h, lane);
        }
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
    .lower_better = true, .unit = "S", .pts_zero = 22.0f, .pts_ref = 10.6f,
    .start = start_100, .update = update, .render = render, .result = result,
};

const event_def_t ev_run400 = {
    .name = "400 M",
    .how = {"TILT LEFT + RIGHT", "IN RHYTHM TO RUN", "WATCH YOUR ENERGY -", "SPRINT EARLY = FADE!"},
    .lower_better = true, .unit = "S", .pts_zero = 100.0f, .pts_ref = 50.0f,
    .start = start_400, .update = update, .render = render, .result = result,
};

const event_def_t ev_hurdles = {
    .name = "110 M HURDLES",
    .how = {"TILT LEFT + RIGHT", "IN RHYTHM TO RUN", "FLICK THE BOARD UP", "TO HOP EACH HURDLE"},
    .lower_better = true, .unit = "S", .pts_zero = 30.0f, .pts_ref = 14.0f,
    .start = start_hurdles, .update = update, .render = render, .result = result,
};
