/*
 * Event 2: LONG JUMP — shake sideways to sprint, flick the board UP to take off.
 *
 * Take-off speed comes from the run-up; take-off angle from how sharp the
 * upward flick is (sweet spot ~22 deg). The jump is measured from the board,
 * so leaving early wastes distance; stepping over the board is a foul.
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

static const char *TAG = "longjump";

#define BOARD_D   40.0f      /* take-off board */
#define PIT_END   50.0f
#define PPM       26.0f
#define CAM_X     150.0f
#define GROUND_Y  404.0f
#define V_RUN     10.5f
#define OPT_DEG   22.0f
#define NSAND     24

typedef enum { PH_READY, PH_RUN, PH_FLIGHT, PH_LAND, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t;
    attempts_t att;
    float d, v, run_ph, cam, h;
    float up_ema;
    float take_d, take_v, take_deg, jump, apex, flight_T;
    float mark;
    bool foul;
    cue_approach_t appr;
    bool cued;
    tiltrun_t tr;
    struct { float x, y, vx, vy, life; } sand[NSAND];
    const char *msg;
    uint16_t msg_col;
} L;

static inline float sx_of(float d)
{
    return CAM_X + (d - L.cam) * PPM;
}

static void new_attempt(void)
{
    L.ph = PH_READY;
    L.t = 0.0f;
    L.d = L.v = L.h = 0.0f;
    L.cam = 0.0f;
    L.up_ema = 0.6f;
    L.foul = false;
    L.cued = false;
    L.msg = "GET READY";
    L.msg_col = C_WHITE;
}

static void start(void)
{
    memset(&L, 0, sizeof(L));
    new_attempt();
}

static void foul(const char *why)
{
    L.foul = true;
    L.ph = PH_LAND;
    L.t = 0.0f;
    L.msg = why;
    L.msg_col = C_RED;
    audio_tone(240.0f, 120.0f, 300, 0.7f);
    board_vibrate(250);
}

static void take_off(float up_g)
{
    if (L.d > BOARD_D) {
        foul("NO JUMP - OVERSTEP");
        return;
    }
    L.take_d = L.d;
    L.take_v = 0.92f * L.v;
    L.take_deg = 12.0f + arena_clampf((up_g - 1.4f) / 2.6f, 0.0f, 1.0f) * 28.0f;
    const float th_eff = arena_clampf(L.take_deg * 45.0f / OPT_DEG, 0.0f, 89.0f) * 0.0174533f;
    L.jump = L.take_v * L.take_v / 9.81f * sinf(2.0f * th_eff) * 0.85f + 0.4f;
    L.mark = fmaxf(0.3f, L.jump - (BOARD_D - L.take_d));
    const float th = L.take_deg * 0.0174533f;
    L.apex = L.jump * tanf(th) * 0.25f;
    L.flight_T = fmaxf(0.45f, L.jump / fmaxf(1.0f, L.take_v * cosf(th)));
    L.ph = PH_FLIGHT;
    L.t = 0.0f;
    L.msg = NULL;
    audio_tone(500.0f, 900.0f, 120, 0.45f);
    board_vibrate(60);
    ESP_LOGI(TAG, "take-off: up %.2fg -> %.0f deg, v %.1f at %.2f m -> jump %.2f, mark %.2f",
             up_g, L.take_deg, L.take_v, L.take_d, L.jump, L.mark);
}

static bool update(float dt, const ev_input_t *in)
{
    L.t += dt;
    float dyn, up;
    motion_take_peaks(&dyn, &up);

    switch (L.ph) {
    case PH_READY:
        if (L.t > 1.2f) {
            L.ph = PH_RUN;
            L.t = 0.0f;
            L.msg = "TILT L + R TO RUN";
            L.msg_col = C_YELLOW;
            audio_tone(880.0f, 880.0f, 80, 0.35f);
            tiltrun_reset(&L.tr);
        }
        break;

    case PH_RUN:
        L.v = tiltrun_update(&L.tr, L.v, V_RUN, dt);
        L.d += L.v * dt;
        L.run_ph += 6.2832f * L.v / (1.6f + 0.26f * L.v) * dt;
        if (L.t > 1.5f) {
            L.msg = "FLICK UP AT THE BOARD!";
        }
        {
            /* aim to leave ~0.3 m before the board after a ~0.25 s reaction */
            const float cue_d = BOARD_D - 0.3f - 0.25f * L.v;
            cue_approach(&L.appr, cue_d - L.d, 12.0f, dt);
            if (!L.cued && L.d >= cue_d) {
                L.cued = true;
                cue(CUE_FLICK);
            }
        }
        if (L.d > BOARD_D - 10.0f && up > fmaxf(1.5f, 1.7f * L.up_ema)) {
            take_off(up);
        } else {
            L.up_ema += (up - L.up_ema) * 0.12f;
            if (L.d > BOARD_D + 0.6f) {
                foul("RAN THROUGH - FOUL");
            }
        }
        L.cam = L.d;
        break;

    case PH_FLIGHT: {
        const float u = fminf(1.0f, L.t / L.flight_T);
        L.d = L.take_d + L.jump * u;
        L.h = 4.0f * L.apex * u * (1.0f - u);
        L.cam = L.d;
        if (u >= 1.0f) {
            L.ph = PH_LAND;
            L.t = 0.0f;
            L.h = 0.0f;
            for (int i = 0; i < NSAND; i++) {
                L.sand[i].x = L.d;
                L.sand[i].y = 0.0f;
                L.sand[i].vx = (arena_frand() - 0.3f) * 4.0f;
                L.sand[i].vy = 1.5f + arena_frand() * 3.0f;
                L.sand[i].life = 0.6f + arena_frand() * 0.4f;
            }
            audio_tone(160.0f, 70.0f, 150, 0.6f);
            board_haptic_rumble(220, 0.9f);
            audio_set_water_level(0.3f);
            static char buf[16];
            snprintf(buf, sizeof(buf), "%.2f M", L.mark);
            L.msg = buf;
            L.msg_col = C_YELLOW;
        }
        break;
    }

    case PH_LAND:
        if (L.foul) {
            L.v = fmaxf(0.0f, L.v - 8.0f * dt);
            L.d += L.v * dt;
            L.cam = L.d;
        }
        for (int i = 0; i < NSAND; i++) {
            if (L.sand[i].life > 0.0f) {
                L.sand[i].life -= dt;
                L.sand[i].x += L.sand[i].vx * dt;
                L.sand[i].y = fmaxf(0.0f, L.sand[i].y + L.sand[i].vy * dt);
                L.sand[i].vy -= 9.81f * dt;
            }
        }
        if (L.t > 2.2f || (L.t > 0.8f && in->tap)) {
            attempts_add(&L.att, L.foul ? -1.0f : L.mark);
            audio_set_water_level(0.0f);
            if (L.att.n >= ATTEMPTS) {
                L.ph = PH_DONE;
                L.t = 0.0f;
                static char buf[24];
                const float b = attempts_best(&L.att);
                if (b < 0.0f) {
                    snprintf(buf, sizeof(buf), "NO MARK");
                } else {
                    snprintf(buf, sizeof(buf), "BEST %.2f M", b);
                }
                L.msg = buf;
                L.msg_col = C_GOLD;
            } else {
                new_attempt();
            }
        }
        break;

    case PH_DONE:
        if (L.t > 2.5f || (L.t > 0.8f && (in->tap || in->btn_ai))) {
            return true;
        }
        break;
    }
    return false;
}

/* ---------- render ---------- */

static void render(void)
{
    char buf[24];
    arena_stadium(L.cam * PPM, L.ph == PH_FLIGHT || L.ph == PH_LAND, L.t);
    gfx_fill_rect(0, ARENA_GROUND_TOP, LCD_W, LCD_H - ARENA_GROUND_TOP, C_GRASS);

    /* runway, board, pit */
    gfx_fill_rect(0, (int)GROUND_Y - 14, LCD_W, 22, C_TRACK);
    const float xb = sx_of(BOARD_D);
    gfx_fill_rect((int)xb - 8, (int)GROUND_Y - 14, 8, 22, C_WHITE);
    gfx_fill_rect((int)xb, (int)GROUND_Y - 14, 3, 22, C_RED);     /* the foul edge */
    const float xp0 = sx_of(BOARD_D + 1.0f), xp1 = sx_of(PIT_END);
    if (xp1 > 0 && xp0 < LCD_W) {
        gfx_fill_rect((int)xp0, (int)GROUND_Y - 16, (int)(xp1 - xp0), 26, C_SAND);
    }
    for (int m = 1; m <= 9; m++) {
        const float x = sx_of(BOARD_D + m);
        if (x > -20 && x < LCD_W + 20) {
            snprintf(buf, sizeof(buf), "%d", m);
            gfx_text((int)x - 4, 424, buf, 2, C_WHITE);
        }
    }

    /* sand burst */
    for (int i = 0; i < NSAND; i++) {
        if (L.sand[i].life > 0.0f) {
            gfx_fill_circle(sx_of(L.sand[i].x), GROUND_Y - L.sand[i].y * PPM, 3.0f, RGB(200, 170, 100));
        }
    }

    /* athlete */
    const float x = sx_of(L.d);
    const float y = GROUND_Y - L.h * PPM;
    stick_pose_t p;
    if (L.ph == PH_READY) {
        stick_pose_stand(&p);
    } else if (L.ph == PH_RUN || (L.ph == PH_LAND && L.foul)) {
        stick_pose_run(&p, L.run_ph, arena_clampf(L.v / V_RUN, 0.0f, 1.0f));
    } else if (L.ph == PH_FLIGHT) {
        /* take-off -> hang -> legs shoot forward for the landing */
        const float u = arena_clampf(L.t / L.flight_T, 0.0f, 1.0f);
        stick_pose_stand(&p);
        p.hip[0] = 1.3f * u + 0.2f;
        p.knee[0] = 1.6f * (1.0f - u) + 0.2f;
        p.hip[1] = -0.5f + 1.9f * u;
        p.knee[1] = 0.3f;
        p.sh[0] = p.sh[1] = 2.6f - 1.2f * u;
        p.elb[0] = p.elb[1] = 0.2f;
        p.lean = 0.25f * (1.0f - u) + 0.45f * u;
    } else if (L.ph == PH_LAND) {
        stick_pose_stand(&p);    /* sitting in the sand */
        p.hip[0] = p.hip[1] = 1.5f;
        p.knee[0] = p.knee[1] = 0.4f;
        p.lean = 0.5f;
        p.sh[0] = p.sh[1] = 1.4f;
        p.hip_dy = 30.0f;
    } else {
        if (attempts_best(&L.att) >= 0.0f) {
            stick_pose_victory(&p, L.t);
        } else {
            stick_pose_stand(&p);
        }
    }
    stick_shadow(x, GROUND_Y, 0.95f);
    stick_draw(x, y, 0.95f, &p, C_YELLOW, C_WHITE);

    /* landing mark */
    if ((L.ph == PH_LAND || L.ph == PH_DONE) && !L.foul) {
        const float lx = sx_of(L.take_d + L.jump);
        gfx_fill_rect((int)lx - 1, (int)GROUND_Y - 40, 2, 30, C_WHITE);
        gfx_fill_rect((int)lx + 1, (int)GROUND_Y - 40, 14, 9, C_RED);
    }

    if (arena_rows(0, 118)) {
        gfx_text(16, 12, "LONG JUMP", 3, C_WHITE);
        attempts_draw(&L.att);
        if (L.ph == PH_RUN || L.ph == PH_READY) {
            tiltrun_meter(&L.tr, 16, 52);
            snprintf(buf, sizeof(buf), "BOARD IN %.0f M", fmaxf(0.0f, BOARD_D - L.d));
            gfx_text(16, 80, buf, 2, BOARD_D - L.d < 10.0f ? C_ORANGE : C_WHITE);
        } else if (L.ph == PH_FLIGHT) {
            snprintf(buf, sizeof(buf), "%.0f DEG", L.take_deg);
            gfx_text(16, 56, buf, 3, fabsf(L.take_deg - OPT_DEG) < 5.0f ? C_GREEN : C_YELLOW);
        }
    }
    if (L.msg) {
        gfx_text_c(240, 150, L.msg, L.ph == PH_RUN ? 2 : 4, L.msg_col);
    }
    if (L.ph == PH_RUN && BOARD_D - L.d < 6.0f && BOARD_D - L.d > 0.0f && ((int)(L.t * 6) & 1)) {
        gfx_text_c(240, 180, "JUMP!", 4, C_ORANGE);
    }
}

static float result(void)
{
    return attempts_best(&L.att);
}

const event_def_t ev_longjump = {
    .name = "LONG JUMP",
    .how = {"TILT L + R IN RHYTHM", "TO RUN, FLICK THE", "BOARD UP ON THE CUE", "DONT STEP OVER IT!"},
    .lower_better = false,
    .unit = "M",
    .pts_zero = 2.2f,
    .pts_ref = 7.6f,
    .start = start,
    .update = update,
    .render = render,
    .result = result,
};
