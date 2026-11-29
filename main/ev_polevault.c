/*
 * Event 9: POLE VAULT — shake to sprint, TAP to plant the pole in the box,
 * then FLICK UP while the pole swings you up.
 *
 * Height = (run speed x plant timing) + push-off flick. Rising bar from 4.00 m,
 * 3 tries per height, three misses in a row ends it.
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

static const char *TAG = "polevault";

#define BOX_D      30.0f
#define PLANT_D    (BOX_D - 4.2f)   /* ideal plant spot */
#define PPM        30.0f
#define CAM_X      150.0f
#define GROUND_Y   430.0f
#define V_RUN      9.5f
#define POLE_LEN   4.6f
#define VAULT_T    1.5f

typedef enum { PH_READY, PH_RUN, PH_VAULT, PH_LAND, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t;
    bar_t bar;
    float d, v, run_ph, cam, h;
    float plant_d, pq, push;
    bool pushed, cleared, noplant;
    float peak;
    float bar_fall;
    cue_approach_t appr;
    bool cued, push_cued;
    tiltrun_t tr;
    const char *msg;
    uint16_t msg_col;
} P;

static inline float sx_of(float d)
{
    return CAM_X + (d - P.cam) * PPM;
}

static void new_vault(void)
{
    P.ph = PH_READY;
    P.t = 0.0f;
    P.d = P.v = P.h = 0.0f;
    P.cam = 0.0f;
    P.pushed = false;
    P.push = 0.25f;
    P.noplant = false;
    P.bar_fall = 0.0f;
    P.cued = false;
    P.push_cued = false;
    static char buf[24];
    snprintf(buf, sizeof(buf), "BAR %.2f M", P.bar.bar);
    P.msg = buf;
    P.msg_col = C_WHITE;
}

static void start(void)
{
    memset(&P, 0, sizeof(P));
    bar_init(&P.bar, 4.00f, 0.20f, 6.40f);
    new_vault();
}

static void finish_vault(void)
{
    P.peak = (2.2f + 0.36f * P.v) * P.pq + 0.7f * P.push;
    P.cleared = !P.noplant && P.peak >= P.bar.bar + 0.05f;
    P.ph = PH_LAND;
    P.t = 0.0f;
    P.h = 0.0f;
    if (P.cleared) {
        P.msg = "CLEARED!";
        P.msg_col = C_GREEN;
        audio_tone(523.25f, 1046.5f, 220, 0.5f);
        audio_set_water_level(0.35f);
    } else {
        P.msg = P.noplant ? "NO PLANT" : "MISS";
        P.msg_col = C_RED;
        audio_tone(240.0f, 120.0f, 260, 0.6f);
        board_haptic_rumble(200, 0.8f);
    }
    ESP_LOGI(TAG, "v %.1f plant err %.2f (q %.2f) push %.2f -> %.2f vs bar %.2f",
             P.v, P.plant_d - PLANT_D, P.pq, P.push, P.peak, P.bar.bar);
}

static bool update(float dt, const ev_input_t *in)
{
    P.t += dt;
    float dyn, up;
    motion_take_peaks(&dyn, &up);

    switch (P.ph) {
    case PH_READY:
        if (P.t > 1.3f) {
            P.ph = PH_RUN;
            P.t = 0.0f;
            P.msg = "TILT L + R TO SPRINT";
            tiltrun_reset(&P.tr);
            P.msg_col = C_YELLOW;
            audio_tone(880.0f, 880.0f, 80, 0.35f);
        }
        break;

    case PH_RUN:
        P.v = tiltrun_update(&P.tr, P.v, V_RUN, dt);
        P.d += P.v * dt;
        P.run_ph += 6.2832f * P.v / (1.6f + 0.26f * P.v) * dt;
        if (PLANT_D - P.d < 6.0f) {
            P.msg = "TAP TO PLANT!";
        }
        {
            const float cue_d = PLANT_D - 0.25f * P.v;
            cue_approach(&P.appr, cue_d - P.d, 10.0f, dt);
            if (!P.cued && P.d >= cue_d) {
                P.cued = true;
                cue(CUE_TAP);
            }
        }
        if ((in->tap || in->btn_ai) && P.d > PLANT_D - 3.0f) {
            P.plant_d = P.d;
            P.pq = arena_clampf(1.0f - fabsf(P.d - PLANT_D) / 1.6f, 0.3f, 1.0f);
            P.ph = PH_VAULT;
            P.t = 0.0f;
            P.msg = "FLICK UP!";
            P.msg_col = C_CYAN;
            audio_tone(300.0f, 200.0f, 80, 0.5f);
            board_haptic_pull(250, 0.9f);
        } else if (P.d > BOX_D - 2.0f) {
            P.noplant = true;
            P.pq = 0.0f;
            finish_vault();
        }
        P.cam = P.d;
        break;

    case PH_VAULT: {
        const float u = fminf(1.0f, P.t / VAULT_T);
        if (!P.push_cued && u >= 0.18f) {
            P.push_cued = true;
            cue(CUE_FLICK);
        }
        /* push-off window while the pole straightens */
        if (!P.pushed && up > 1.5f && u > 0.1f) {   /* ignore leftover run-up shake */
            P.pushed = true;
            const bool in_window = u > 0.2f && u < 0.6f;
            P.push = in_window ? arena_clampf((up - 1.4f) / 2.6f, 0.3f, 1.0f) : 0.15f;
            P.msg = in_window ? "PUSH!" : (u <= 0.2f ? "TOO EARLY" : "TOO LATE");
            P.msg_col = in_window ? C_GREEN : C_ORANGE;
            board_vibrate(40);
        }
        const float est = (2.2f + 0.36f * P.v) * P.pq + 0.7f * P.push;
        P.d = P.plant_d + (BOX_D + 1.6f - P.plant_d) * u;
        P.h = fmaxf(0.0f, (est - 1.0f) * sinf(fminf(1.0f, u * 1.25f) * 3.14159f));
        P.cam = P.d;
        if (u >= 1.0f) {
            finish_vault();
        }
        break;
    }

    case PH_LAND:
        if (!P.cleared && !P.noplant) {
            P.bar_fall = fminf(1.0f, P.bar_fall + dt * 2.0f);
        }
        if (P.noplant) {
            P.v = fmaxf(0.0f, P.v - 8.0f * dt);
            P.d += P.v * dt;
            P.cam = P.d;
        }
        if (P.t > 1.8f || (P.t > 0.7f && in->tap)) {
            bar_result(&P.bar, P.cleared);
            audio_set_water_level(0.0f);
            if (P.bar.out) {
                P.ph = PH_DONE;
                P.t = 0.0f;
                static char buf[24];
                if (P.bar.best < 0.0f) {
                    snprintf(buf, sizeof(buf), "NO HEIGHT");
                } else {
                    snprintf(buf, sizeof(buf), "BEST %.2f M", P.bar.best);
                }
                P.msg = buf;
                P.msg_col = C_GOLD;
            } else {
                new_vault();
            }
        }
        break;

    case PH_DONE:
        if (P.t > 2.5f || (P.t > 0.8f && (in->tap || in->btn_ai))) {
            return true;
        }
        break;
    }
    return false;
}

static void render(void)
{
    arena_stadium(P.cam * PPM, P.ph != PH_READY, P.t);
    gfx_fill_rect(0, ARENA_GROUND_TOP, LCD_W, LCD_H - ARENA_GROUND_TOP, C_GRASS);
    gfx_fill_rect(0, (int)GROUND_Y - 10, LCD_W, 18, C_TRACK);

    /* plant zone hint, box, mat, uprights and bar */
    const float xz0 = sx_of(PLANT_D - 0.8f), xz1 = sx_of(PLANT_D + 0.8f);
    gfx_fill_rect((int)xz0, (int)GROUND_Y + 8, (int)(xz1 - xz0), 4, C_GREEN);
    const float xbox = sx_of(BOX_D);
    gfx_fill_rect((int)xbox - 10, (int)GROUND_Y - 4, 12, 8, RGB(40, 40, 50));
    gfx_fill_rect((int)xbox + 8, (int)GROUND_Y - 50, (int)(5.0f * PPM), 58, RGB(40, 90, 200));
    gfx_fill_rect((int)xbox + 8, (int)GROUND_Y - 50, (int)(5.0f * PPM), 6, RGB(70, 130, 240));
    const float xu = sx_of(BOX_D + 0.6f);
    const float by = GROUND_Y - P.bar.bar * PPM;
    gfx_fill_rect((int)xu - 3, (int)by - 8, 6, (int)(GROUND_Y - by) + 8, RGB(200, 200, 210));
    if (P.bar_fall > 0.0f) {
        gfx_line(xu, by, xu + 60.0f * P.bar_fall + 4, by + (GROUND_Y - 54 - by) * P.bar_fall, 4.0f, C_ORANGE);
    } else {
        gfx_line(xu - 24, by, xu + 24, by, 3.0f, C_ORANGE);
    }

    /* athlete + pole */
    const float x = sx_of(P.d);
    const float y = GROUND_Y - P.h * PPM;
    stick_pose_t p;
    if (P.ph == PH_RUN || (P.ph == PH_LAND && P.noplant)) {
        stick_pose_run(&p, P.run_ph, arena_clampf(P.v / V_RUN, 0.0f, 1.0f));
        p.sh[0] = p.sh[1] = 1.2f;   /* both hands on the pole */
        p.elb[0] = p.elb[1] = 0.6f;
    } else if (P.ph == PH_VAULT) {
        const float u = arena_clampf(P.t / VAULT_T, 0.0f, 1.0f);
        stick_pose_stand(&p);
        p.sh[0] = p.sh[1] = 2.9f;
        p.elb[0] = p.elb[1] = 0.1f;
        p.hip[0] = p.hip[1] = 0.6f + 1.4f * sinf(u * 3.14159f);
        p.knee[0] = p.knee[1] = 1.2f * sinf(u * 3.14159f);
        p.lean = -0.4f * sinf(u * 3.14159f);
    } else if ((P.ph == PH_LAND && P.cleared) || (P.ph == PH_DONE && P.bar.best >= 0.0f)) {
        stick_pose_victory(&p, P.t);
    } else {
        stick_pose_stand(&p);
    }
    stick_shadow(x, GROUND_Y, 0.9f);
    stick_draw(x, y, 0.9f, &p, C_YELLOW, C_WHITE);

    float hx, hy;
    stick_hand(x, y, 0.9f, &p, 1, &hx, &hy);
    const uint16_t pole = RGB(230, 210, 120);
    if (P.ph == PH_RUN || P.ph == PH_READY || (P.ph == PH_LAND && P.noplant)) {
        /* carried, tip forward and low */
        gfx_line(hx - 40, hy - 18, hx + POLE_LEN * PPM * 0.75f, hy + 34, 3.0f, pole);
    } else if (P.ph == PH_VAULT && P.t / VAULT_T < 0.7f) {
        gfx_line(xbox - 4, GROUND_Y, hx, hy, 3.0f, pole);   /* planted in the box */
    }

    if (arena_rows(0, 118)) {
        bar_draw(&P.bar, "POLE VAULT");
        if (P.ph == PH_RUN) {
            tiltrun_meter(&P.tr, 16, 82);
        }
    }
    if (P.msg) {
        gfx_text_c(240, 150, P.msg, 4, P.msg_col);
    }
}

static float result(void)
{
    return P.bar.best;
}

const event_def_t ev_polevault = {
    .name = "POLE VAULT",
    .how = {"TILT L + R TO SPRINT", "TAP TO PLANT ON THE", "CUE, THEN FLICK UP", "TO PUSH OFF"},
    .lower_better = false, .unit = "M", .pts_zero = 2.0f, .pts_ref = 5.4f,
    .start = start, .update = update, .render = render, .result = result,
};
