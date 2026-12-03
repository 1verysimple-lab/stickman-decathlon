/*
 * Event 3: SHOT PUT — tilt to aim, then one hard push.
 *
 * Release speed comes only from the push (peak dynamic g), angle from the
 * board's tilt relative to the "ready" hold (sweet spot ~40 deg). Ten seconds
 * per attempt, three attempts, best counts.
 *
 * Rules 2: the push keeps paying up to ~7.5 g (rules 1 maxed out at 6 g, so every
 * good put landed on ~22 m), the angle counts for more, and so does holding the
 * board steady while you aim. The landing shows POWER / ANGLE / STEADY.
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

static const char *TAG = "shotput";

#define PPM       20.0f
#define CAM_X     130.0f
#define GROUND_Y  404.0f
#define OPT_DEG   40.0f
#define PUSH_G    1.9f      /* a push must beat this (calm hands are ~0.1 g) */
#define TIME_LIMIT 10.0f

typedef enum { PH_READY, PH_AIM, PH_PUSH, PH_FLIGHT, PH_LAND, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t;
    attempts_t att;
    float aim, rel_deg, rel_peak;
    float range, apex, flight_T;
    float bx, by;           /* shot position (m) */
    float cam;
    float mark;
    bool foul;
    bool aim_in, push_cued;
    float in_zone_t;
    float wobble;           /* how much the board shook while aiming (g, smoothed) */
    float pw, steady;       /* the put's breakdown, shown on landing */
    const char *msg;
    uint16_t msg_col;
} S;

#define AIM_LO 34.0f
#define AIM_HI 46.0f

static inline float sx_of(float d)
{
    return CAM_X + (d - S.cam) * PPM;
}

static inline float sy_of(float h)
{
    return GROUND_Y - h * PPM;
}

static void new_attempt(void)
{
    S.ph = PH_READY;
    S.t = 0.0f;
    S.cam = 0.0f;
    S.foul = false;
    S.aim_in = false;
    S.push_cued = false;
    S.in_zone_t = 0.0f;
    S.wobble = 0.0f;
    S.pw = -1.0f;
    S.msg = "HOLD STILL";
    S.msg_col = C_WHITE;
}

static void start(void)
{
    memset(&S, 0, sizeof(S));
    new_attempt();
}

static void release(void)
{
    float pw = arena_clampf((S.rel_peak - 1.7f) / 5.8f, 0.0f, 1.0f);
    pw = powf(pw, 0.8f);
    const float v = 6.0f + 9.0f * pw;
    const float th = arena_clampf(S.rel_deg * 45.0f / OPT_DEG, 0.0f, 89.0f) * 0.0174533f;
    S.range = v * v / 9.81f * sinf(2.0f * th) + 1.0f;   /* + release height */
    /* technique: off the 40 deg sweet spot costs more than the bare physics would,
     * and a shaky hold before the push costs up to 6 % */
    const float dev = fabsf(S.rel_deg - OPT_DEG) / 15.0f;
    S.range *= fmaxf(0.6f, 1.0f - 0.35f * dev * dev);
    S.steady = arena_clampf(1.0f - (S.wobble - 0.08f) / 0.5f, 0.0f, 1.0f);
    S.range *= 0.94f + 0.06f * S.steady;
    S.pw = pw;
    S.range *= 1.0f + 0.004f * arena_wind();             /* a heavy ball: wind barely matters */
    S.mark = fmaxf(0.3f, S.range);
    S.apex = fmaxf(2.2f, 2.0f + S.range * tanf(th) * 0.25f);
    S.flight_T = 0.6f + S.range / 18.0f;
    S.ph = PH_FLIGHT;
    S.t = 0.0f;
    audio_play_pitch(SND_WHOOSH, 0.7f, 0.7f);
    board_haptic_rumble(160, 0.8f);
    ESP_LOGI(TAG, "push: peak %.2fg pw %.2f -> v %.1f, %.0f deg, steady %.2f, %.2f m", S.rel_peak, pw, v, S.rel_deg,
             S.steady, S.mark);
}

static bool update(float dt, const ev_input_t *in)
{
    S.t += dt;
    float dyn, up;
    motion_take_peaks(&dyn, &up);
    S.aim = motion_tilt_deg();

    switch (S.ph) {
    case PH_READY:
        if (S.t > 1.0f && S.t - dt <= 1.0f) {
            motion_set_tilt_ref();
        }
        if (S.t > 1.3f) {
            S.ph = PH_AIM;
            S.t = 0.0f;
            S.msg = "TILT TO AIM - PUSH!";
            S.msg_col = C_YELLOW;
            audio_tone(880.0f, 880.0f, 80, 0.35f);
        }
        break;

    case PH_AIM: {
        /* Eyes-free aiming: tick on entering the sweet spot, "PUSH" once held there. */
        const bool in = S.aim >= AIM_LO && S.aim <= AIM_HI;
        const bool out = S.aim < AIM_LO - 3.0f || S.aim > AIM_HI + 3.0f;
        if (in && !S.aim_in) {
            cue(CUE_AIM_OK);
            S.in_zone_t = 0.0f;
            S.push_cued = false;
        }
        if (in) {
            S.aim_in = true;
            S.in_zone_t += dt;
            if (!S.push_cued && S.in_zone_t > 0.35f) {
                S.push_cued = true;
                cue(CUE_THROW);
            }
        } else if (out) {
            S.aim_in = false;
        }
        S.wobble += (dyn - S.wobble) * fminf(1.0f, dt * 4.0f);   /* the last ~quarter second */
        if (S.t > 0.3f && dyn > PUSH_G) {
            S.ph = PH_PUSH;
            S.t = 0.0f;
            S.rel_peak = dyn;
            S.rel_deg = S.aim;
            S.msg = NULL;
        } else if (S.t > TIME_LIMIT) {
            S.foul = true;
            S.ph = PH_LAND;
            S.t = 0.0f;
            S.msg = "TIME! FOUL";
            S.msg_col = C_RED;
            audio_play(SND_WHISTLE, 0.7f);
            board_vibrate(250);
        }
        break;
    }

    case PH_PUSH:
        S.rel_peak = fmaxf(S.rel_peak, dyn);
        if (S.t > 0.12f) {
            release();
        }
        break;

    case PH_FLIGHT: {
        const float u = fminf(1.0f, S.t / S.flight_T);
        const float h0 = 2.0f;
        S.bx = 0.6f + (S.mark - 0.6f) * u;
        S.by = h0 * (1.0f - u) + 4.0f * (S.apex - h0 * 0.5f) * u * (1.0f - u);
        S.cam = fmaxf(0.0f, S.bx - 6.0f);
        if (u >= 1.0f) {
            S.ph = PH_LAND;
            S.t = 0.0f;
            audio_play_pitch(SND_THUD, 0.9f, 0.75f);
            board_haptic_rumble(180, 1.0f);
            static char buf[16];
            snprintf(buf, sizeof(buf), "%.2f M", S.mark);
            S.msg = buf;
            S.msg_col = C_YELLOW;
            audio_set_water_level(0.3f);
        }
        break;
    }

    case PH_LAND:
        if (S.t > 2.2f || (S.t > 0.8f && in->tap)) {
            attempts_add(&S.att, S.foul ? -1.0f : S.mark);
            audio_set_water_level(0.0f);
            if (S.att.n >= ATTEMPTS) {
                S.ph = PH_DONE;
                S.t = 0.0f;
                static char buf[24];
                const float b = attempts_best(&S.att);
                if (b < 0.0f) {
                    snprintf(buf, sizeof(buf), "NO MARK");
                } else {
                    snprintf(buf, sizeof(buf), "BEST %.2f M", b);
                }
                S.msg = buf;
                S.msg_col = C_GOLD;
            } else {
                new_attempt();
            }
        }
        break;

    case PH_DONE:
        if (S.t > 2.5f || (S.t > 0.8f && (in->tap || in->btn_ai))) {
            return true;
        }
        break;
    }
    return false;
}

/* ---------- render ---------- */

static void render(void)
{
    char buf[40];
    arena_stadium(S.cam * PPM, S.ph == PH_FLIGHT || S.ph == PH_LAND, S.t);
    gfx_fill_rect(0, ARENA_GROUND_TOP, LCD_W, LCD_H - ARENA_GROUND_TOP, C_GRASS);

    /* throwing circle + stop board */
    const float cx = sx_of(-0.4f);
    gfx_fill_rect((int)cx - 30, (int)GROUND_Y - 4, 60, 10, RGB(150, 150, 155));
    gfx_fill_rect((int)sx_of(0.5f), (int)GROUND_Y - 12, 6, 16, C_LINE);

    /* distance lines every 2 m */
    for (int m = 2; m <= 26; m += 2) {
        const float x = sx_of((float)m);
        if (x < -30 || x > LCD_W + 30) {
            continue;
        }
        gfx_fill_rect((int)x - 1, ARENA_GROUND_TOP + 30, 2, LCD_H - ARENA_GROUND_TOP - 30, m % 10 ? C_GRASS_D : C_LINE);
        if (m % 4 == 0) {
            snprintf(buf, sizeof(buf), "%d", m);
            gfx_text((int)x + 4, 446, buf, 2, C_WHITE);
        }
    }

    /* athlete */
    const float ax = sx_of(-0.4f);
    stick_pose_t p;
    stick_pose_stand(&p);
    bool holding = false;
    if (S.ph == PH_AIM) {
        /* coiled: lean back, shot tucked at the neck */
        p.lean = -0.25f;
        p.hip[1] = 0.35f;
        p.knee[1] = 0.6f;
        p.sh[1] = 2.3f;
        p.elb[1] = 2.6f;
        p.sh[0] = 1.5f;
        holding = true;
    } else if (S.ph == PH_PUSH) {
        const float k = arena_clampf(S.t / 0.12f, 0.0f, 1.0f);
        p.lean = -0.25f + 0.6f * k;
        p.sh[1] = 2.3f - 0.4f * k;
        p.elb[1] = 2.6f * (1.0f - k);
        p.sh[0] = 1.5f - 1.6f * k;
        holding = true;
    } else if (S.ph == PH_FLIGHT || (S.ph == PH_LAND && !S.foul)) {
        p.lean = 0.35f;
        p.sh[1] = 1.9f;
        p.elb[1] = 0.1f;
        p.sh[0] = -0.6f;
    } else if (S.ph == PH_DONE && attempts_best(&S.att) >= 0.0f) {
        stick_pose_celebrate(&p, S.t);
    } else if (S.ph == PH_READY) {
        p.sh[1] = 2.3f;
        p.elb[1] = 2.6f;
        holding = true;
    }
    arena_target_line(sx_of(arena_target()), GROUND_Y);
    stick_shadow(ax, GROUND_Y, 1.0f);
    stick_style_me(NULL);
    stick_draw(ax, GROUND_Y, 1.0f, &p, stick_player_body(), C_WHITE);

    const uint16_t shot = RGB(70, 70, 80);
    if (holding) {
        float hx, hy;
        stick_hand(ax, GROUND_Y, 1.0f, &p, 1, &hx, &hy);
        gfx_fill_circle(hx, hy, 6.0f, shot);
    } else if (S.ph == PH_FLIGHT) {
        gfx_fill_circle(sx_of(S.bx), sy_of(S.by), 6.0f, shot);
    } else if ((S.ph == PH_LAND || S.ph == PH_DONE) && !S.foul) {
        const float lx = sx_of(S.mark);
        gfx_fill_circle(lx, GROUND_Y - 4, 6.0f, shot);
        gfx_fill_rect((int)lx - 1, (int)GROUND_Y - 34, 2, 30, C_WHITE);
        gfx_fill_rect((int)lx + 1, (int)GROUND_Y - 34, 14, 9, C_RED);
    }

    if (arena_rows(0, 118)) {
        gfx_text(16, 12, "SHOT PUT", 3, C_WHITE);
        attempts_draw(&S.att);
        if (S.ph == PH_AIM || S.ph == PH_READY) {
            arena_angle_gauge(16, 60, S.ph == PH_READY ? 0.0f : S.aim, 34.0f, 46.0f);
            if (S.ph == PH_AIM) {
                snprintf(buf, sizeof(buf), "%.0f S", fmaxf(0.0f, TIME_LIMIT - S.t));
                gfx_text(16, 88, buf, 2, S.t > TIME_LIMIT - 3.0f ? C_RED : C_WHITE);
            }
        } else if (S.ph == PH_FLIGHT) {
            snprintf(buf, sizeof(buf), "%.1f M", S.bx);
            gfx_text(16, 56, buf, 3, C_YELLOW);
        }
    }
    if (S.msg) {
        gfx_text_c(240, 150, S.msg, S.ph == PH_AIM ? 2 : 4, S.msg_col);
    }
    /* why it went that far: the put's breakdown */
    if (S.ph == PH_LAND && !S.foul && S.pw >= 0.0f) {
        snprintf(buf, sizeof(buf), "POWER %d%%  ANGLE %.0f  STEADY %d%%", (int)lroundf(S.pw * 100.0f), S.rel_deg,
                 (int)lroundf(S.steady * 100.0f));
        gfx_text_c(240, 196, buf, 2, C_WHITE);
    }
}

static float result(void)
{
    return attempts_best(&S.att);
}

const event_def_t ev_shotput = {
    .key = "shot", .rules = 2,
    .state = &S, .state_size = sizeof(S),
    .name = "SHOT PUT",
    .how = {"TILT TO AIM ~40 DEG", "THEN ONE HARD PUSH", "FORWARD WITH THE BOARD", NULL},
    .lower_better = false,
    .unit = "M",
    .pts_zero = 3.0f,
    .pts_ref = 21.0f,
    .start = start,
    .update = update,
    .render = render,
    .result = result,
};
