/*
 * Event 4: HIGH JUMP — shake to run in, flick UP at the take-off spot, then
 * TWIST the board at the top to arch over the bar.
 *
 * Peak height = run speed + flick sharpness - timing error + arch bonus
 * (a fast twist near the top of the jump). Rising bar: 3 tries per height,
 * three misses in a row and you're out. Result = highest bar cleared.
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

static const char *TAG = "highjump";

#define TAKE_D    14.0f     /* ideal take-off spot */
#define BAR_D     15.2f
#define PPM       50.0f
#define CAM_X     150.0f
#define GROUND_Y  420.0f
#define V_RUN     8.0f
#define FLIGHT_T  1.05f

typedef enum { PH_READY, PH_RUN, PH_FLIGHT, PH_LAND, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t;
    bar_t bar;
    float d, v, run_ph, cam;
    float up_ema;
    float take_d, peak, arch;
    bool arched, cleared, balk;
    float h;                /* current hip lift (m) */
    float bar_fall;         /* bar knocked: 0..1 fall animation */
    cue_approach_t appr;
    bool cued, twist_cued;
    tiltrun_t tr;
    const char *msg;
    uint16_t msg_col;
} H;

static inline float sx_of(float d)
{
    return CAM_X + (d - H.cam) * PPM;
}

static void new_jump(void)
{
    H.ph = PH_READY;
    H.t = 0.0f;
    H.d = H.v = H.h = 0.0f;
    H.cam = 0.0f;
    H.up_ema = 0.6f;
    H.arched = false;
    H.arch = 0.0f;
    H.balk = false;
    H.bar_fall = 0.0f;
    H.cued = false;
    H.twist_cued = false;
    static char buf[24];
    snprintf(buf, sizeof(buf), "BAR %.2f M", H.bar.bar);
    H.msg = buf;
    H.msg_col = C_WHITE;
}

static void start(void)
{
    memset(&H, 0, sizeof(H));
    bar_init(&H.bar, 1.60f, 0.08f, 2.60f);
    new_jump();
}

static void take_off(float up)
{
    const float fl = arena_clampf((up - 1.4f) / 2.6f, 0.0f, 1.0f);
    const float err = fabsf(H.d - TAKE_D);
    H.take_d = H.d;
    H.peak = 0.95f + 0.10f * fminf(H.v, V_RUN) + 0.6f * fl - 0.25f * err;
    H.ph = PH_FLIGHT;
    H.t = 0.0f;
    H.msg = "TWIST AT THE TOP!";
    H.msg_col = C_CYAN;
    audio_tone(500.0f, 900.0f, 120, 0.45f);
    board_vibrate(50);
    ESP_LOGI(TAG, "take-off at %.2f (err %.2f) v %.1f flick %.2fg -> peak %.2f (bar %.2f)",
             H.d, err, H.v, up, H.peak, H.bar.bar);
}

static void land(void)
{
    H.cleared = !H.balk && (H.peak + H.arch) >= H.bar.bar + 0.02f;
    H.ph = PH_LAND;
    H.t = 0.0f;
    H.h = 0.0f;
    if (H.cleared) {
        H.msg = "CLEARED!";
        H.msg_col = C_GREEN;
        audio_tone(523.25f, 1046.5f, 220, 0.5f);
        audio_set_water_level(0.35f);
    } else {
        H.msg = H.balk ? "NO JUMP" : "MISS";
        H.msg_col = C_RED;
        audio_tone(240.0f, 120.0f, 260, 0.6f);
        board_haptic_rumble(200, 0.8f);
    }
    ESP_LOGI(TAG, "peak %.2f + arch %.2f vs bar %.2f -> %s", H.peak, H.arch, H.bar.bar, H.cleared ? "clear" : "miss");
}

static bool update(float dt, const ev_input_t *in)
{
    H.t += dt;
    float dyn, up;
    motion_take_peaks(&dyn, &up);
    const float gyro = motion_take_gyro_peak();

    switch (H.ph) {
    case PH_READY:
        if (H.t > 1.3f) {
            H.ph = PH_RUN;
            H.t = 0.0f;
            H.msg = "TILT L + R TO RUN IN";
            tiltrun_reset(&H.tr);
            H.msg_col = C_YELLOW;
            audio_tone(880.0f, 880.0f, 80, 0.35f);
        }
        break;

    case PH_RUN:
        H.v = tiltrun_update(&H.tr, H.v, V_RUN, dt);
        H.d += H.v * dt;
        H.run_ph += 6.2832f * H.v / (1.6f + 0.26f * H.v) * dt;
        if (TAKE_D - H.d < 4.0f) {
            H.msg = "FLICK UP!";
        }
        {
            const float cue_d = TAKE_D - 0.25f * H.v;
            cue_approach(&H.appr, cue_d - H.d, 8.0f, dt);
            if (!H.cued && H.d >= cue_d) {
                H.cued = true;
                cue(CUE_FLICK);
            }
        }
        if (H.d > TAKE_D - 3.0f && up > fmaxf(1.5f, 1.7f * H.up_ema)) {
            take_off(up);
        } else {
            H.up_ema += (up - H.up_ema) * 0.12f;
            if (H.d > TAKE_D + 0.7f) {
                H.balk = true;   /* ran under the bar */
                land();
            }
        }
        H.cam = H.d;
        break;

    case PH_FLIGHT: {
        const float u = fminf(1.0f, H.t / FLIGHT_T);
        H.d = H.take_d + 2.6f * u;
        H.h = (H.peak - 0.95f + 0.25f) * 4.0f * u * (1.0f - u);
        H.cam = H.d;
        if (!H.twist_cued && u >= 0.28f) {
            H.twist_cued = true;
            cue(CUE_TWIST);
        }
        /* Arch: a fast twist near the top of the jump. */
        if (!H.arched && gyro > 300.0f) {
            H.arched = true;
            H.arch = (u > 0.3f && u < 0.75f) ? 0.15f : 0.05f;
            board_vibrate(40);
            if (H.arch > 0.1f) {
                H.msg = "ARCH!";
                H.msg_col = C_GREEN;
            }
        }
        if (u >= 1.0f) {
            land();
        }
        break;
    }

    case PH_LAND:
        if (!H.cleared) {
            H.bar_fall = fminf(1.0f, H.bar_fall + dt * 2.5f);
        }
        if (H.t > 1.8f || (H.t > 0.7f && in->tap)) {
            bar_result(&H.bar, H.cleared);
            audio_set_water_level(0.0f);
            if (H.bar.out) {
                H.ph = PH_DONE;
                H.t = 0.0f;
                static char buf[24];
                if (H.bar.best < 0.0f) {
                    snprintf(buf, sizeof(buf), "NO HEIGHT");
                } else {
                    snprintf(buf, sizeof(buf), "BEST %.2f M", H.bar.best);
                }
                H.msg = buf;
                H.msg_col = C_GOLD;
            } else {
                new_jump();
            }
        }
        break;

    case PH_DONE:
        if (H.t > 2.5f || (H.t > 0.8f && (in->tap || in->btn_ai))) {
            return true;
        }
        break;
    }
    return false;
}

static void render(void)
{
    arena_stadium(H.cam * PPM, H.ph != PH_READY, H.t);
    gfx_fill_rect(0, ARENA_GROUND_TOP, LCD_W, LCD_H - ARENA_GROUND_TOP, C_TRACK);
    gfx_fill_rect(0, (int)GROUND_Y + 10, LCD_W, LCD_H - (int)GROUND_Y - 10, C_GRASS);

    /* take-off mark, mat, standards and bar */
    const float xt = sx_of(TAKE_D);
    gfx_fill_rect((int)xt - 2, (int)GROUND_Y - 2, 4, 12, C_WHITE);
    const float xb = sx_of(BAR_D);
    gfx_fill_rect((int)xb + 4, (int)GROUND_Y - 38, (int)(3.0f * PPM), 46, RGB(40, 90, 200));
    gfx_fill_rect((int)xb + 4, (int)GROUND_Y - 38, (int)(3.0f * PPM), 6, RGB(70, 130, 240));
    const float by = GROUND_Y - H.bar.bar * PPM;
    gfx_fill_rect((int)xb - 3, (int)by - 10, 6, (int)(GROUND_Y - by) + 10, RGB(200, 200, 210));
    if (H.bar_fall > 0.0f) {
        const float fy = by + (GROUND_Y - 40 - by) * H.bar_fall;
        gfx_line(xb, by, xb + 70.0f * H.bar_fall + 4, fy, 4.0f, C_ORANGE);
    } else {
        gfx_fill_rect((int)xb - 2, (int)by - 2, 6, 5, C_ORANGE);   /* bar seen end-on */
        gfx_line(xb - 26, by, xb + 26, by, 3.0f, C_ORANGE);
    }

    /* athlete */
    const float x = sx_of(H.d);
    stick_pose_t p;
    if (H.ph == PH_RUN) {
        stick_pose_run(&p, H.run_ph, arena_clampf(H.v / V_RUN, 0.0f, 1.0f));
    } else if (H.ph == PH_FLIGHT) {
        const float u = arena_clampf(H.t / FLIGHT_T, 0.0f, 1.0f);
        stick_pose_stand(&p);
        p.hip[0] = p.hip[1] = 1.0f + 0.6f * sinf(u * 3.14159f);
        p.knee[0] = p.knee[1] = 0.6f;
        p.sh[0] = p.sh[1] = 2.4f;
        p.lean = H.arched ? -0.9f : -0.3f;   /* lay back over the bar */
    } else if (H.ph == PH_LAND && H.cleared) {
        stick_pose_victory(&p, H.t);
    } else if (H.ph == PH_DONE && H.bar.best >= 0.0f) {
        stick_pose_victory(&p, H.t);
    } else {
        stick_pose_stand(&p);
    }
    const float y = GROUND_Y - H.h * PPM;
    stick_shadow(x, GROUND_Y, 0.95f);
    stick_draw(x, y, 0.95f, &p, C_YELLOW, C_WHITE);

    if (arena_rows(0, 118)) {
        bar_draw(&H.bar, "HIGH JUMP");
        if (H.ph == PH_RUN) {
            tiltrun_meter(&H.tr, 16, 82);
        }
    }
    if (H.msg) {
        gfx_text_c(240, 150, H.msg, H.ph == PH_RUN ? 3 : 4, H.msg_col);
    }
}

static float result(void)
{
    return H.bar.best;
}

const event_def_t ev_highjump = {
    .name = "HIGH JUMP",
    .how = {"TILT L + R TO RUN IN", "FLICK UP ON THE CUE", "TWIST THE BOARD AT", "THE TOP TO ARCH!"},
    .lower_better = false, .unit = "M", .pts_zero = 1.0f, .pts_ref = 2.15f,
    .start = start, .update = update, .render = render, .result = result,
};
