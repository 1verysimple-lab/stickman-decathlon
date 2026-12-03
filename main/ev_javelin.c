/*
 * Event 8: JAVELIN — shake to run up, tilt to aim, thrust the board to throw.
 *
 * Release speed = some of your run-up speed + throw power (peak g of the
 * thrust). Release angle = how far the board is tilted from the "ready" hold
 * when you throw (sweet spot ~36 deg). Distance is measured from the foul line,
 * so throwing early wastes metres; crossing the line is a foul. Three attempts.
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

static const char *TAG = "javelin";

#define LINE_D    30.0f      /* foul line (end of the runway) */
#define PPM       12.0f
#define CAM_X     150.0f
#define GROUND_Y  404.0f
#define V_RUN     8.5f
#define OPT_DEG   36.0f
#define JAV_LEN   2.6f       /* metres */
#define FIELD_END 130.0f

typedef enum { PH_READY, PH_RUN, PH_THROW, PH_FLIGHT, PH_LAND, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t;
    attempts_t att;
    float d, v, run_ph, cam;
    float aim;              /* live tilt (deg) */
    float peak_ema;         /* typical per-frame shake peak while running */
    float rel_peak;         /* strongest g during the throw window */
    float rel_deg, rel_d, rel_v;
    float range, land_d, apex, flight_T;
    float jx, jy, jang;     /* javelin position (m) and angle (rad) */
    float mark;
    bool foul;
    cue_approach_t appr;
    bool cued, aim_in;
    float aim_cue_t;
    tiltrun_t tr;
    float pitch_ref;        /* aim = forward/back tilt from the ready hold */
    const char *msg;
    uint16_t msg_col;
    stick_ribbon_t rib;           /* headband ribbon */
    float fdt;                    /* last frame time (ribbon physics runs on the first strip) */
} J;

#define AIM_LO 30.0f
#define AIM_HI 42.0f

/* Tick when the tilt enters the sweet spot (with a little hysteresis). */
static void aim_cue(float dt)
{
    J.aim_cue_t += dt;
    const bool in = J.aim >= AIM_LO && J.aim <= AIM_HI;
    const bool out = J.aim < AIM_LO - 3.0f || J.aim > AIM_HI + 3.0f;
    if (in && !J.aim_in && J.aim_cue_t > 0.5f) {
        cue(CUE_AIM_OK);
        J.aim_cue_t = 0.0f;
    }
    if (in) {
        J.aim_in = true;
    } else if (out) {
        J.aim_in = false;
    }
}

static inline float sx_of(float d)
{
    return CAM_X + (d - J.cam) * PPM;
}

static inline float sy_of(float h)
{
    return GROUND_Y - h * PPM;
}

static void new_attempt(void)
{
    J.ph = PH_READY;
    J.t = 0.0f;
    J.d = J.v = 0.0f;
    J.cam = 0.0f;
    J.peak_ema = 1.0f;
    J.foul = false;
    J.cued = false;
    J.aim_in = false;
    J.msg = "HOLD STILL";
    J.msg_col = C_WHITE;
}

static void start(void)
{
    memset(&J, 0, sizeof(J));
    new_attempt();
}

static void release(void)
{
    /* Power 0..1 from the thrust: ~2 g is a weak push, ~6.5 g a real throw. */
    float pw = arena_clampf((J.rel_peak - 2.0f) / 4.5f, 0.0f, 1.0f);
    pw = powf(pw, 0.8f);
    J.rel_v = 0.7f * J.v + 20.0f * pw;
    const float th = arena_clampf(J.rel_deg * 45.0f / OPT_DEG, 0.0f, 89.0f) * 0.0174533f;
    J.range = fmaxf(0.5f, J.rel_v * J.rel_v / 9.81f * sinf(2.0f * th) * 1.1f);
    J.range *= 1.0f + 0.012f * arena_wind();
    J.mark = J.range - (LINE_D - J.rel_d);
    if (J.mark < 0.5f) {
        J.mark = 0.5f;
    }
    J.land_d = LINE_D + J.mark;
    J.apex = fminf(28.0f, J.range * tanf(th) * 0.25f);
    J.flight_T = 1.0f + J.range / 30.0f;
    J.ph = PH_FLIGHT;
    J.t = 0.0f;
    audio_play_pitch(SND_WHOOSH, 0.7f, 1.15f);
    audio_set_water_level(0.35f);
    ESP_LOGI(TAG, "throw: peak %.2fg pw %.2f run %.1f -> v %.1f, %.0f deg, range %.1f, mark %.2f",
             J.rel_peak, pw, J.v, J.rel_v, J.rel_deg, J.range, J.mark);
}

static void recal(void)
{
    J.pitch_ref = asinf(arena_clampf(motion_pitch(), -1.0f, 1.0f));
    J.tr.center = motion_roll();
    J.aim_in = false;
}

static bool update(float dt, const ev_input_t *in)
{
    J.t += dt;
    J.fdt = dt;
    float dyn, up;
    motion_take_peaks(&dyn, &up);
    /* Aim with the forward/back tilt so it doesn't fight the left/right running. */
    J.aim = fabsf(asinf(arena_clampf(motion_pitch(), -1.0f, 1.0f)) - J.pitch_ref) * 57.2958f;

    switch (J.ph) {
    case PH_READY:
        if (J.t > 1.0f && J.t - dt <= 1.0f) {
            J.pitch_ref = asinf(arena_clampf(motion_pitch(), -1.0f, 1.0f));   /* this hold = 0 deg */
        }
        if (J.t > 1.3f) {
            J.ph = PH_RUN;
            J.t = 0.0f;
            J.msg = "TILT L + R TO RUN";
            tiltrun_reset(&J.tr);
            J.msg_col = C_YELLOW;
            audio_tone(880.0f, 880.0f, 80, 0.35f);
        }
        break;

    case PH_RUN:
        J.v = tiltrun_update(&J.tr, J.v, V_RUN, dt);
        J.d += J.v * dt;
        J.run_ph += 6.2832f * J.v / (1.6f + 0.26f * J.v) * dt;
        if (J.t > 1.2f) {
            J.msg = "TILT TO AIM - THRUST!";
        }
        aim_cue(dt);
        {
            /* throw cue so a ~0.25 s reaction releases just before the line */
            const float cue_d = LINE_D - 0.8f - 0.25f * J.v;
            cue_approach(&J.appr, cue_d - J.d, 12.0f, dt);
            if (!J.cued && J.d >= cue_d) {
                J.cued = true;
                cue(CUE_THROW);
            }
        }
        /* A throw is one spike well above the running shake. */
        if (J.d > 6.0f && dyn > fmaxf(2.4f, 1.6f * J.peak_ema)) {
            J.ph = PH_THROW;
            J.t = 0.0f;
            J.rel_peak = dyn;
            J.rel_deg = J.aim;
            J.rel_d = J.d;
            J.msg = NULL;
            board_vibrate(90);
        } else {
            J.peak_ema += (dyn - J.peak_ema) * 0.12f;
        }
        /* like the real thing there's a clock: no throw in 30 s is a foul (and never stuck) */
        if (J.d >= LINE_D || J.t > 30.0f) {
            J.foul = true;
            J.mark = -1.0f;
            J.ph = PH_LAND;
            J.t = 0.0f;
            J.msg = J.d >= LINE_D ? "FOUL!" : "TIME! NO THROW";
            J.msg_col = C_RED;
            audio_play(SND_WHISTLE, 0.7f);
            board_vibrate(250);
        }
        J.cam = J.d;
        break;

    case PH_THROW:
        /* Collect the whole spike (~0.12 s), then let it fly. */
        J.rel_peak = fmaxf(J.rel_peak, dyn);
        J.v = fmaxf(0.0f, J.v - 6.0f * dt);
        J.d += J.v * dt;
        J.cam = J.d;
        if (J.t > 0.12f) {
            release();
        }
        break;

    case PH_FLIGHT: {
        J.v = fmaxf(0.0f, J.v - 6.0f * dt);
        const float u = fminf(1.0f, J.t / J.flight_T);
        const float h0 = 2.0f;
        J.jx = J.rel_d + (J.land_d - J.rel_d) * u;
        J.jy = h0 * (1.0f - u) + 4.0f * J.apex * u * (1.0f - u);
        const float dydu = -h0 + 4.0f * J.apex * (1.0f - 2.0f * u);
        J.jang = atan2f(dydu, J.land_d - J.rel_d);
        J.cam = fmaxf(J.d, J.jx - 4.0f);
        if (u >= 1.0f) {
            J.ph = PH_LAND;
            J.t = 0.0f;
            audio_play_pitch(SND_THUD, 0.9f, 1.3f);
            board_vibrate(70);
            static char buf[16];
            snprintf(buf, sizeof(buf), "%.2f M", J.mark);
            J.msg = buf;
            J.msg_col = C_YELLOW;
        }
        break;
    }

    case PH_LAND:
        if (J.t > 0.3f) {
            audio_set_water_level(0.1f);
        }
        if (J.t > 2.2f || (J.t > 0.8f && in->tap)) {
            attempts_add(&J.att, J.foul ? -1.0f : J.mark);
            audio_set_water_level(0.0f);
            if (J.att.n >= ATTEMPTS) {
                J.ph = PH_DONE;
                J.t = 0.0f;
                static char buf[24];
                const float b = attempts_best(&J.att);
                if (b < 0.0f) {
                    snprintf(buf, sizeof(buf), "NO MARK");
                } else {
                    snprintf(buf, sizeof(buf), "BEST %.2f M", b);
                }
                J.msg = buf;
                J.msg_col = C_GOLD;
            } else {
                new_attempt();
            }
        }
        break;

    case PH_DONE:
        if (J.t > 2.5f || (J.t > 0.8f && (in->tap || in->btn_ai))) {
            return true;
        }
        break;
    }
    return false;
}

/* ---------- render ---------- */

static void draw_field(void)
{
    const float cam_px = J.cam * PPM;
    arena_stadium(cam_px, J.ph == PH_FLIGHT || J.ph == PH_LAND, J.t);
    gfx_fill_rect(0, ARENA_GROUND_TOP, LCD_W, LCD_H - ARENA_GROUND_TOP, C_GRASS);

    /* mowing stripes every 5 m */
    for (int k = (int)floorf((J.cam - 15.0f) / 5.0f); k < (int)((J.cam + 40.0f) / 5.0f); k++) {
        if (k & 1) {
            const float x = sx_of(k * 5.0f);
            gfx_fill_rect((int)x, ARENA_GROUND_TOP, (int)(5.0f * PPM), LCD_H - ARENA_GROUND_TOP, C_GRASS_D);
        }
    }

    /* runway */
    const float x0 = sx_of(0.0f), x1 = sx_of(LINE_D);
    gfx_fill_rect((int)fmaxf(-1, x0), (int)GROUND_Y - 14, (int)(fminf(LCD_W + 1, x1) - fmaxf(-1, x0)), 22, C_TRACK);
    gfx_fill_rect((int)x1 - 3, (int)GROUND_Y - 30, 6, 44, C_LINE);   /* foul line */

    /* distance lines from the foul line */
    for (int m = 10; m <= (int)(FIELD_END - LINE_D); m += 10) {
        const float x = sx_of(LINE_D + m);
        if (x < -30 || x > LCD_W + 30) {
            continue;
        }
        gfx_fill_rect((int)x - 1, ARENA_GROUND_TOP + 8, 2, LCD_H - ARENA_GROUND_TOP - 8, C_LINE);
        char buf[8];
        snprintf(buf, sizeof(buf), "%dM", m);
        gfx_text((int)x + 4, 446, buf, 2, C_WHITE);
    }
}

static void draw_javelin(float x, float y, float ang)
{
    const float L = JAV_LEN * PPM * 1.4f;   /* a bit longer than life, so you can see it */
    const float dx = cosf(ang) * L * 0.5f, dy = -sinf(ang) * L * 0.5f;
    gfx_line(x - dx, y - dy, x + dx, y + dy, 2.5f, RGB(230, 230, 235));
    gfx_line(x + dx * 0.8f, y + dy * 0.8f, x + dx, y + dy, 3.0f, RGB(60, 60, 70));
}

static void draw_athlete(void)
{
    const float x = sx_of(J.d);
    stick_pose_t p;
    bool holding = true;
    if (J.ph == PH_READY) {
        stick_pose_stand(&p);
    } else if (J.ph == PH_RUN) {
        stick_pose_run(&p, J.run_ph, arena_clampf(J.v / V_RUN, 0.0f, 1.0f));
    } else if (J.ph == PH_THROW) {
        stick_pose_run(&p, J.run_ph, 0.6f);
        holding = true;
    } else {
        stick_pose_stand(&p);
        holding = false;
        if (J.ph == PH_FLIGHT || (J.ph == PH_LAND && !J.foul)) {
            p.sh[1] = 2.2f;   /* follow-through */
            p.lean = 0.35f;
        }
        if (J.ph == PH_DONE && attempts_best(&J.att) >= 0.0f) {
            stick_pose_celebrate(&p, J.t);
        }
    }
    if (holding) {
        if (J.ph == PH_THROW) {
            const float k = arena_clampf(J.t / 0.12f, 0.0f, 1.0f);
            p.sh[1] = -2.5f + 4.6f * k;   /* arm whips over */
            p.elb[1] = 0.4f;
            p.lean = 0.1f - 0.3f * (1.0f - k);
        } else {
            p.sh[1] = -2.5f;              /* carried back over the shoulder */
            p.elb[1] = 0.5f;
        }
    }
    arena_target_line(sx_of(LINE_D + arena_target()), GROUND_Y);
    stick_shadow(x, GROUND_Y, 0.9f);
    if (gfx_clip_y0() == 0) {
        stick_ribbon_follow(&J.rib, x, GROUND_Y, 0.9f, &p, -J.v * PPM, 0.0f, J.fdt);
    }
    stick_style_me(&J.rib);
    stick_draw(x, GROUND_Y, 0.9f, &p, stick_player_body(), C_WHITE);
    if (holding) {
        float hx, hy;
        stick_hand(x, GROUND_Y, 0.9f, &p, 1, &hx, &hy);
        const float aim = J.ph == PH_THROW ? J.rel_deg : J.aim;
        draw_javelin(hx + 8.0f, hy, arena_clampf(aim, 0.0f, 80.0f) * 0.0174533f);
    }
}

static void render(void)
{
    char buf[24];
    draw_field();
    draw_athlete();

    if (J.ph == PH_FLIGHT) {
        draw_javelin(sx_of(J.jx), sy_of(J.jy), J.jang);
    } else if ((J.ph == PH_LAND || J.ph == PH_DONE) && !J.foul && J.mark > 0.0f) {
        /* stuck in the ground, plus a marker flag */
        const float lx = sx_of(J.land_d);
        draw_javelin(lx - 8.0f, GROUND_Y - 6.0f, -0.6f);
        gfx_fill_rect((int)lx - 1, (int)GROUND_Y - 34, 2, 34, C_WHITE);
        gfx_fill_rect((int)lx + 1, (int)GROUND_Y - 34, 14, 9, C_RED);
    }

    /* HUD */
    if (arena_rows(0, 118)) {
        gfx_text(16, 12, "JAVELIN", 3, C_WHITE);
        attempts_draw(&J.att);
        if (J.ph == PH_RUN || J.ph == PH_READY) {
            tiltrun_meter(&J.tr, 16, 52);
            arena_angle_gauge(16, 82, J.ph == PH_READY ? 0.0f : J.aim, 30.0f, 42.0f);
        } else if (J.ph == PH_FLIGHT) {
            snprintf(buf, sizeof(buf), "%.1f M", fmaxf(0.0f, J.jx - LINE_D));
            gfx_text(16, 56, buf, 3, C_YELLOW);
        }
    }
    if (J.msg) {
        gfx_text_c(240, 150, J.msg, J.ph == PH_RUN ? 2 : 4, J.msg_col);
    }
    if (J.ph == PH_RUN && LINE_D - J.d < 8.0f && ((int)(J.t * 6) & 1)) {
        gfx_text_c(240, 180, "THROW NOW!", 3, C_ORANGE);
    }
}

static float result(void)
{
    return attempts_best(&J.att);
}

const event_def_t ev_javelin = {
    .recal = recal,
    .key = "javelin", .rules = 1,
    .state = &J, .state_size = sizeof(J),
    .name = "JAVELIN",
    .how = {"TILT L + R TO RUN UP", "TIP FORWARD/BACK TO", "AIM ~36 DEG, THRUST", "THE BOARD ON THE CUE"},
    .lower_better = false,
    .unit = "M",
    .pts_zero = 8.0f,
    .pts_ref = 70.0f,
    .start = start,
    .update = update,
    .render = render,
    .result = result,
};
