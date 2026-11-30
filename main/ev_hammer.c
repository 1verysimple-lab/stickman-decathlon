/*
 * Event 7: HAMMER THROW: wind the hammer up by tilting a ball around the ring
 * track, then TAP to let go when it passes the green zone (facing the field).
 *
 * Power = ring speed at release. Direction = where the ball is when you let
 * go: outside the sector is a foul. 12 seconds, at least one full lap, three
 * attempts.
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

static const char *TAG = "hammer";

#define PPM        7.0f
#define CAM_X      120.0f
#define GROUND_Y   404.0f
#define SECTOR     45.0f      /* +- degrees that count as facing the field */
#define TIME_LIMIT 12.0f

typedef enum { PH_READY, PH_SPIN, PH_FLIGHT, PH_LAND, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t;
    attempts_t att;
    float spin, rate, heading;    /* total degrees, deg/s, 0..360 */
    float mark, apex, flight_T;
    float bx, by, cam;
    bool foul;
    float last_tick;              /* for the whoosh per half turn */
    bool in_sector;               /* for the "let go now" ding */
    ringball_t rb;                /* the wind-up: ball around the ring track */
    const char *msg;
    uint16_t msg_col;
    stick_ribbon_t rib;           /* headband ribbon */
    float fdt;                    /* last frame time (ribbon physics runs on the first strip) */
} Q;

static inline float sx_of(float d)
{
    return CAM_X + (d - Q.cam) * PPM;
}

static void new_attempt(void)
{
    Q.ph = PH_READY;
    Q.t = 0.0f;
    Q.cam = 0.0f;
    Q.foul = false;
    Q.msg = "HOLD STILL";
    Q.msg_col = C_WHITE;
}

static void start(void)
{
    memset(&Q, 0, sizeof(Q));
    new_attempt();
}

static float sector_err(void)
{
    return fminf(Q.heading, 360.0f - Q.heading);
}

static void foul(const char *why)
{
    Q.foul = true;
    Q.ph = PH_LAND;
    Q.t = 0.0f;
    Q.msg = why;
    Q.msg_col = C_RED;
    audio_play(SND_WHISTLE, 0.7f);
    board_vibrate(250);
}

static void release(void)
{
    const float err = sector_err();
    if (err > SECTOR) {
        foul("OUT OF SECTOR");
        return;
    }
    float pw = arena_clampf((fabsf(Q.rate) - 60.0f) / 260.0f, 0.0f, 1.0f);   /* ring speed, deg/s */
    pw = powf(pw, 0.85f);
    Q.mark = fmaxf(1.0f, 8.0f + 62.0f * pw * (1.0f - 0.35f * err / SECTOR));
    Q.mark *= 1.0f + 0.006f * arena_wind();
    Q.apex = Q.mark * 0.18f;
    Q.flight_T = 1.2f + Q.mark / 30.0f;
    Q.ph = PH_FLIGHT;
    Q.t = 0.0f;
    audio_play_pitch(SND_WHOOSH, 0.7f, 0.9f);
    board_haptic_rumble(200, 0.8f);
    ESP_LOGI(TAG, "release: %.0f deg turned, rate %.0f dps (pw %.2f), sector err %.0f -> %.2f m",
             Q.spin, Q.rate, pw, err, Q.mark);
}

static bool update(float dt, const ev_input_t *in)
{
    Q.t += dt;
    Q.fdt = dt;

    switch (Q.ph) {
    case PH_READY:
        if (Q.t > 1.0f && Q.t - dt <= 1.0f) {
            ringball_reset(&Q.rb, 180.0f);   /* start at the back, opposite the field */
        }
        if (Q.t > 1.3f) {
            Q.ph = PH_SPIN;
            Q.t = 0.0f;
            Q.msg = "SPIN! TAP TO THROW";
            Q.msg_col = C_YELLOW;
            audio_tone(880.0f, 880.0f, 80, 0.35f);
        }
        break;

    case PH_SPIN: {
        /* Wind-up: roll the ball around the ring with tilt instead of spinning
         * the board (safer, and you can see what you're doing). */
        ringball_update(&Q.rb, dt);
        Q.spin = Q.rb.deg;
        Q.rate = ringball_ang_speed(&Q.rb);
        Q.heading = fmodf(180.0f + Q.spin + 3600.0f, 360.0f);   /* 0 = facing the field */
        const float half = floorf(fabsf(Q.spin) / 180.0f);
        if (half != Q.last_tick && fabsf(Q.rate) > 60.0f) {
            Q.last_tick = half;
            audio_tone(180.0f + fabsf(Q.rate) * 0.9f, 120.0f, 50, 0.25f);
        }
        /* Eyes-free release: ding each time you swing round to face the field. */
        const bool facing = sector_err() <= SECTOR;
        if (facing && !Q.in_sector && fabsf(Q.spin) >= 360.0f) {
            cue(CUE_RELEASE);
        }
        Q.in_sector = facing;
        if (in->tap || in->btn_ai || in->btn_boot) {
            if (fabsf(Q.spin) < 360.0f) {
                foul("ONE LAP FIRST!");
            } else {
                release();
            }
        } else if (Q.t > TIME_LIMIT) {
            foul("TIME! FOUL");
        }
        break;
    }

    case PH_FLIGHT: {
        const float u = fminf(1.0f, Q.t / Q.flight_T);
        Q.bx = Q.mark * u;
        Q.by = 1.6f * (1.0f - u) + 4.0f * Q.apex * u * (1.0f - u);
        Q.cam = fmaxf(0.0f, Q.bx - 12.0f);
        if (u >= 1.0f) {
            Q.ph = PH_LAND;
            Q.t = 0.0f;
            audio_play_pitch(SND_THUD, 0.9f, 1.0f);
            board_vibrate(70);
            audio_set_water_level(0.3f);
            static char buf[16];
            snprintf(buf, sizeof(buf), "%.2f M", Q.mark);
            Q.msg = buf;
            Q.msg_col = C_YELLOW;
        }
        break;
    }

    case PH_LAND:
        if (Q.t > 2.2f || (Q.t > 0.8f && in->tap)) {
            attempts_add(&Q.att, Q.foul ? -1.0f : Q.mark);
            audio_set_water_level(0.0f);
            if (Q.att.n >= ATTEMPTS) {
                Q.ph = PH_DONE;
                Q.t = 0.0f;
                static char buf[24];
                const float b = attempts_best(&Q.att);
                if (b < 0.0f) {
                    snprintf(buf, sizeof(buf), "NO MARK");
                } else {
                    snprintf(buf, sizeof(buf), "BEST %.2f M", b);
                }
                Q.msg = buf;
                Q.msg_col = C_GOLD;
            } else {
                new_attempt();
            }
        }
        break;

    case PH_DONE:
        if (Q.t > 2.5f || (Q.t > 0.8f && (in->tap || in->btn_ai))) {
            return true;
        }
        break;
    }
    return false;
}

/* Wind-up ring: concrete track, the release sector (green, at the top, facing
 * the field) and the ball. */
static void draw_ring(void)
{
    ringball_draw_track(RGB(120, 124, 132), RGB(70, 74, 84));
    const int segs = 8;
    for (int i = 0; i < segs; i++) {
        const float a0 = (-SECTOR + 2.0f * SECTOR * i / segs) * 0.0174533f;
        const float a1 = (-SECTOR + 2.0f * SECTOR * (i + 1) / segs) * 0.0174533f;
        const float xs[4] = {RING_CX + sinf(a0) * RING_RIN, RING_CX + sinf(a0) * RING_ROUT,
                             RING_CX + sinf(a1) * RING_ROUT, RING_CX + sinf(a1) * RING_RIN};
        const float ys[4] = {RING_CY - cosf(a0) * RING_RIN, RING_CY - cosf(a0) * RING_ROUT,
                             RING_CY - cosf(a1) * RING_ROUT, RING_CY - cosf(a1) * RING_RIN};
        gfx_fill_quad(xs, ys, RGB(60, 150, 80));
    }
    gfx_text_c((int)RING_CX, (int)(RING_CY - RING_ROUT - 2), "THROW", 1, C_WHITE);
    const bool good = sector_err() <= SECTOR && fabsf(Q.spin) >= 360.0f;
    ringball_draw_ball(&Q.rb, good ? C_GREEN : RGB(230, 200, 60));
}

static void render(void)
{
    char buf[24];
    arena_stadium(Q.cam * PPM, Q.ph == PH_FLIGHT || Q.ph == PH_LAND, Q.t);
    gfx_fill_rect(0, ARENA_GROUND_TOP, LCD_W, LCD_H - ARENA_GROUND_TOP, C_GRASS);

    /* cage + circle, distance lines every 10 m */
    const float xc = sx_of(0.0f);
    gfx_fill_rect((int)xc - 26, (int)GROUND_Y - 3, 52, 9, RGB(150, 150, 155));
    for (int k = -2; k <= 2; k += 4) {
        gfx_fill_rect((int)xc - 34 + (k + 2) * 17, (int)GROUND_Y - 110, 2, 110, RGB(90, 90, 100));
    }
    for (int m = 10; m <= 80; m += 10) {
        const float x = sx_of((float)m);
        if (x < -30 || x > LCD_W + 30) {
            continue;
        }
        gfx_fill_rect((int)x - 1, ARENA_GROUND_TOP + 30, 2, LCD_H - ARENA_GROUND_TOP - 30, C_LINE);
        snprintf(buf, sizeof(buf), "%dM", m);
        gfx_text((int)x + 4, 446, buf, 2, C_WHITE);
    }

    /* athlete: arms out, swapping front/back with the spin */
    stick_pose_t p;
    stick_pose_stand(&p);
    bool holding = Q.ph == PH_READY || Q.ph == PH_SPIN;
    if (Q.ph == PH_SPIN) {
        const float c = cosf(Q.heading * 0.0174533f);
        p.sh[1] = 1.57f * c;
        p.sh[0] = -1.57f * c;
        p.elb[0] = p.elb[1] = 0.0f;
        p.knee[0] = p.knee[1] = 0.4f;
        p.hip_dy = 4.0f;
    } else if (Q.ph == PH_FLIGHT || (Q.ph == PH_LAND && !Q.foul)) {
        p.sh[1] = 1.7f;
        p.sh[0] = -1.2f;
        p.lean = 0.3f;
    } else if (Q.ph == PH_DONE && attempts_best(&Q.att) >= 0.0f) {
        stick_pose_celebrate(&p, Q.t);
    }
    const float ax = sx_of(0.0f);
    arena_target_line(sx_of(arena_target()), GROUND_Y);
    stick_shadow(ax, GROUND_Y, 1.0f);
    if (gfx_clip_y0() == 0) {
        const float k = Q.ph == PH_SPIN ? arena_clampf(fabsf(Q.rate) / 320.0f, 0.0f, 1.0f) : 0.0f;
        stick_ribbon_follow(&Q.rib, ax, GROUND_Y, 1.0f, &p, -cosf(Q.heading * 0.0174533f) * k * 320.0f, 0.0f, Q.fdt);
    }
    stick_style(stick_player_band(), &Q.rib);
    stick_draw(ax, GROUND_Y, 1.0f, &p, stick_player_body(), C_WHITE);

    /* the hammer: a heavy ball on a wire */
    const uint16_t ball = RGB(60, 62, 70), wire = RGB(200, 200, 210);
    if (holding) {
        float hx, hy;
        stick_hand(ax, GROUND_Y, 1.0f, &p, 1, &hx, &hy);
        /* the ball swings round the thrower: wide circle seen from the side */
        const float a = Q.heading * 0.0174533f;
        const float bxp = ax + sinf(a) * 46.0f, byp = hy + 14.0f - cosf(a) * 10.0f;
        gfx_line(hx, hy, bxp, byp, 1.5f, wire);
        gfx_fill_circle(bxp, byp, 7.0f, C_BLACK);
        gfx_fill_circle(bxp, byp, 6.0f, ball);
    } else if (Q.ph == PH_FLIGHT) {
        const float x = sx_of(Q.bx), y = GROUND_Y - Q.by * PPM * 3.0f;
        const float a = Q.t * 14.0f;   /* the wire tumbles behind the ball */
        gfx_line(x, y, x - cosf(a) * 22.0f, y - sinf(a) * 22.0f, 1.5f, wire);
        gfx_fill_circle(x, y, 7.0f, C_BLACK);
        gfx_fill_circle(x, y, 6.0f, ball);
    } else if ((Q.ph == PH_LAND || Q.ph == PH_DONE) && !Q.foul) {
        const float lx = sx_of(Q.mark);
        gfx_fill_circle(lx, GROUND_Y - 5, 6.0f, ball);
        gfx_line(lx, GROUND_Y - 5, lx - 22.0f, GROUND_Y - 1, 1.5f, wire);
        gfx_fill_rect((int)lx - 1, (int)GROUND_Y - 34, 2, 30, C_WHITE);
        gfx_fill_rect((int)lx + 1, (int)GROUND_Y - 34, 14, 9, C_RED);
    }

    if (arena_rows(0, 118)) {
        gfx_text(16, 12, "HAMMER", 3, C_WHITE);
        attempts_draw(&Q.att);
        if (Q.ph == PH_SPIN) {
            const float k = arena_clampf(fabsf(Q.rate) / 320.0f, 0.0f, 1.0f);
            gfx_fill_rect(14, 50, 204, 16, C_DARK);
            gfx_fill_rect(16, 52, (int)(200 * k), 12, k > 0.7f ? C_GREEN : (k > 0.35f ? C_YELLOW : C_ORANGE));
            snprintf(buf, sizeof(buf), "%.1f LAPS", fabsf(Q.spin) / 360.0f);
            gfx_text(16, 74, buf, 2, C_WHITE);
            snprintf(buf, sizeof(buf), "%.0f S", fmaxf(0.0f, TIME_LIMIT - Q.t));
            gfx_text(16, 96, buf, 2, Q.t > TIME_LIMIT - 3.0f ? C_RED : C_WHITE);
        } else if (Q.ph == PH_FLIGHT) {
            snprintf(buf, sizeof(buf), "%.1f M", Q.bx);
            gfx_text(16, 56, buf, 3, C_YELLOW);
        }
    }
    if (Q.ph == PH_SPIN) {
        draw_ring();
    }
    if (Q.msg) {
        gfx_text_c(240, 150, Q.msg, Q.ph == PH_SPIN ? 2 : 4, Q.msg_col);
    }
}

static float result(void)
{
    return attempts_best(&Q.att);
}

const event_def_t ev_hammer = {
    .key = "hammer", .rules = 1,
    .state = &Q, .state_size = sizeof(Q),
    .name = "HAMMER THROW",
    .how = {"TILT TO ROLL THE BALL", "AROUND THE RING FAST", "TAP TO THROW WHEN IT", "PASSES THE GREEN ZONE"},
    .lower_better = false, .unit = "M", .pts_zero = 6.0f, .pts_ref = 52.0f,
    .start = start, .update = update, .render = render, .result = result,
};
