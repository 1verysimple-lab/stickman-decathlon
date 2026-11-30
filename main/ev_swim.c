/*
 * Event 5: SWIMMING 200 M — tilt to swim the ball around a round pool.
 *
 * The swimmer glides like a marble in water: tilt to accelerate, plan the
 * curve, and keep off the walls (each hit bounces you and takes speed off).
 * 8 laps of 25 m, either direction. Three CPU swimmers in the other lanes.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "board.h"
#include "gfx.h"
#include "audio.h"
#include "motion.h"
#include "event.h"
#include "rewind.h"
#include "arena.h"
#include "ghost.h"

static const char *TAG = "swim";

#define LAPS      8
#define LAP_M     25.0f
#define DIST      (LAPS * LAP_M)
#define NRIVAL    3
#define NBUB      24

typedef enum { PH_READY, PH_SWIM, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t, race_t;
    ringball_t b;
    int dir;                    /* +1 clockwise, -1 anticlockwise, 0 not decided */
    int lap;
    float fin;
    float stroke_ph;
    struct { float T, d, fin; uint16_t col; float lane; } rv[NRIVAL];
    struct { float x, y, life; } bub[NBUB];
    int bub_i;
    int walls_heard;
    float bub_t;
    const char *msg;
    float msg_t;
    uint16_t msg_col;
} W;

static void msg(const char *m, uint16_t c, float t)
{
    W.msg = m;
    W.msg_col = c;
    W.msg_t = t;
}

static float my_dist(void)
{
    return W.dir ? fmaxf(0.0f, W.dir * W.b.deg / 360.0f * LAP_M) : fabsf(W.b.deg) / 360.0f * LAP_M;
}

static void start(void)
{
    memset(&W, 0, sizeof(W));
    W.fin = -1.0f;
    static const float T0[NRIVAL] = {19.0f, 22.0f, 26.0f};
    float T[NRIVAL];
    arena_rival_times(EV_SWIM, T0, T);
    const uint16_t c[NRIVAL] = {RGB(229, 57, 53), RGB(70, 200, 110), RGB(200, 90, 240)};
    const float lane[NRIVAL] = {-32.0f, 0.0f, 32.0f};
    for (int i = 0; i < NRIVAL; i++) {
        W.rv[i].T = T[i] * (1.0f + (arena_frand() - 0.5f) * 0.03f);
        W.rv[i].fin = -1.0f;
        W.rv[i].col = c[i];
        W.rv[i].lane = lane[i];
    }
    if (ghost_active()) {
        W.rv[1].col = GHOST_COL;   /* the middle-lane rival replays the ghost */
    }
    msg("TAKE YOUR MARKS", C_WHITE, 99.0f);
    audio_set_water_level(0.0f);
}

static bool update(float dt, const ev_input_t *in)
{
    W.t += dt;
    if (W.msg_t > 0.0f) {
        W.msg_t -= dt;
    }

    switch (W.ph) {
    case PH_READY:
        if (W.t > 1.0f && W.t - dt <= 1.0f) {
            ringball_reset(&W.b, 0.0f);   /* on the start line at the top */
        }
        if (W.t > 1.6f) {
            W.ph = PH_SWIM;
            W.t = 0.0f;
            msg("GO!", C_GREEN, 0.8f);
            audio_play(SND_BANG, 0.9f);
            board_vibrate(120);
            audio_set_water_level(0.25f);
        }
        break;

    case PH_SWIM:
    case PH_DONE: {
        if (W.ph == PH_SWIM) {
            W.race_t += dt;
            ringball_update(&W.b, dt);
            if (!W.dir && fabsf(W.b.deg) > 45.0f) {
                W.dir = W.b.deg > 0.0f ? 1 : -1;   /* whichever way you set off */
            }
            const float d = my_dist();
            ghost_rec(W.race_t, d);
            const int lap = (int)(d / LAP_M);
            if (lap > W.lap) {
                W.lap = lap;
                if (W.lap == LAPS - 1) {
                    msg("LAST LAP!", C_GOLD, 1.0f);
                    audio_play(SND_BELL, 0.7f);
                } else if (W.lap < LAPS) {
                    static char buf[24];
                    snprintf(buf, sizeof(buf), "LAP %d", W.lap + 1);
                    msg(buf, C_CYAN, 0.8f);
                    audio_tone(880.0f, 1175.0f, 100, 0.4f);
                }
                static const uint16_t p[] = {40, 40, 40};
                board_haptic_pattern(p, 3, 0.8f);
            }
            if (d >= DIST) {
                W.fin = W.race_t;
                rewind_mark_finish();
                W.ph = PH_DONE;
                W.t = 0.0f;
                audio_play(SND_HORN, 0.45f);
                board_vibrate(250);
                static char buf[16];
                snprintf(buf, sizeof(buf), "%.2f S", W.fin);
                msg(buf, C_YELLOW, 99.0f);
                ESP_LOGI(TAG, "finish %.2f s, wall hits %d", W.fin, W.b.wall_hits);
            }
            /* bubbles behind the swimmer */
            W.bub_t -= dt;
            if (W.bub_t <= 0.0f && ringball_speed(&W.b) > 60.0f) {
                W.bub_t = 0.06f;
                W.bub[W.bub_i].x = W.b.x + (arena_frand() - 0.5f) * 8.0f;
                W.bub[W.bub_i].y = W.b.y + (arena_frand() - 0.5f) * 8.0f;
                W.bub[W.bub_i].life = 0.6f;
                W.bub_i = (W.bub_i + 1) % NBUB;
            }
            {
                const float sp = ringball_speed(&W.b);
                const float before = W.stroke_ph;
                W.stroke_ph += dt * (3.0f + sp / 60.0f);
                /* a hand hits the water every half arm turn */
                if (sp > 30.0f && floorf(W.stroke_ph / 3.14159f) != floorf(before / 3.14159f)) {
                    audio_play_pitch(SND_STROKE, 0.2f + 0.25f * fminf(1.0f, sp / 250.0f), 0.9f + arena_frand() * 0.2f);
                }
                if (W.b.wall_hits != W.walls_heard) {
                    W.walls_heard = W.b.wall_hits;
                    audio_play_pitch(SND_STROKE, 0.6f, 0.6f);   /* thump into the wall */
                }
            }
        } else {
            W.race_t += dt;   /* rivals keep swimming in */
            if ((W.t > 1.0f && (in->tap || in->btn_ai || in->btn_boot)) || W.t > 4.0f) {
                audio_set_water_level(0.0f);
                return true;
            }
        }
        for (int i = 0; i < NRIVAL; i++) {
            const ghost_t *g = i == 1 ? ghost_active() : NULL;
            if (g) {
                W.rv[i].d = fminf(ghost_dist(g, W.race_t), DIST + 2.0f);
                if (W.rv[i].fin < 0.0f && W.race_t >= g->fin) {
                    W.rv[i].fin = g->fin;
                }
            } else if (W.rv[i].fin < 0.0f) {
                /* quick start, then steady pace */
                const float tt = W.race_t;
                const float tau = 1.2f, T = W.rv[i].T;
                const float vm = DIST / (T - tau * (1.0f - expf(-T / tau)));
                W.rv[i].d = vm * (tt - tau * (1.0f - expf(-tt / tau)));
                if (W.rv[i].d >= DIST) {
                    W.rv[i].d = DIST;
                    W.rv[i].fin = W.race_t;
                }
            }
        }
        for (int i = 0; i < NBUB; i++) {
            if (W.bub[i].life > 0.0f) {
                W.bub[i].life -= dt;
            }
        }
        break;
    }
    }
    return false;
}

static void render(void)
{
    char buf[24];
    gfx_fill_rect(0, 0, LCD_W, LCD_H, RGB(200, 205, 210));   /* tiles */
    ringball_draw_track(RGB(40, 140, 210), RGB(225, 228, 232));

    /* rivals: caps in their lanes, going the same way as you */
    const float rm = 0.5f * (RING_RIN + RING_ROUT);
    const int dir = W.dir ? W.dir : 1;
    for (int i = 0; i < NRIVAL; i++) {
        const float a = dir * (W.rv[i].d / LAP_M) * 6.28318f;
        const float r = rm + W.rv[i].lane;
        const float x = RING_CX + sinf(a) * r, y = RING_CY - cosf(a) * r;
        if (i == 1 && ghost_active()) {
            gfx_fill_circle_alpha(x, y, 9.5f, GHOST_COL, 150);
            gfx_text_c((int)x, (int)y - 22, ghost_label(), 1, GHOST_COL);
        } else {
            gfx_fill_circle(x, y, 9.0f, C_BLACK);
            gfx_fill_circle(x, y, 7.5f, W.rv[i].col);
        }
    }

    for (int i = 0; i < NBUB; i++) {
        if (W.bub[i].life > 0.0f) {
            gfx_fill_circle_alpha(W.bub[i].x, W.bub[i].y, 2.0f + 4.0f * (0.6f - W.bub[i].life),
                                  C_WHITE, (uint8_t)(W.bub[i].life * 300.0f));
        }
    }

    /* the swimmer: yellow cap with arms windmilling across the direction of travel */
    if (W.ph != PH_READY || W.t > 1.0f) {
        const float sp = ringball_speed(&W.b);
        if (sp > 20.0f) {
            const float hx = W.b.vx / sp, hy = W.b.vy / sp;   /* heading */
            const float px = -hy, py = hx;                     /* across */
            for (int s = -1; s <= 1; s += 2) {
                const float k = sinf(W.stroke_ph + (s > 0 ? 3.14159f : 0.0f));
                const float ex = W.b.x + px * s * 14.0f + hx * k * 12.0f;
                const float ey = W.b.y + py * s * 14.0f + hy * k * 12.0f;
                gfx_line(W.b.x + px * s * 6.0f, W.b.y + py * s * 6.0f, ex, ey, 4.0f, RGB(240, 200, 160));
            }
        }
        ringball_draw_ball(&W.b, C_YELLOW);
    }

    /* HUD */
    if (arena_rows(0, 70)) {
        gfx_text(16, 12, "SWIM 200 M", 2, C_BLACK);
        snprintf(buf, sizeof(buf), "%.2f", W.fin >= 0.0f ? W.fin : W.race_t);
        gfx_text(16, 34, buf, 3, C_BLACK);
        snprintf(buf, sizeof(buf), "LAP %d/%d", W.lap < LAPS ? W.lap + 1 : LAPS, LAPS);
        gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 12, buf, 2, C_BLACK);
        int place = 1;
        for (int i = 0; i < NRIVAL; i++) {
            if (W.rv[i].d > my_dist()) {
                place++;
            }
        }
        snprintf(buf, sizeof(buf), "%d%s PLACE", place, place == 1 ? "ST" : place == 2 ? "ND" : place == 3 ? "RD" : "TH");
        gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 34, buf, 2, place == 1 ? RGB(200, 140, 0) : C_BLACK);
    }
    if (W.ph == PH_SWIM && W.race_t < 4.0f) {
        gfx_text_c(240, 440, "TILT TO SWIM AROUND", 2, C_BLACK);
    }
    if (W.msg && W.msg_t > 0.0f) {
        gfx_text_c((int)RING_CX, (int)RING_CY - 14, W.msg, W.ph == PH_DONE ? 3 : 2, W.msg_col);
    }
}

static float result(void)
{
    return W.fin;
}

static int place(void)
{
    if (W.fin < 0.0f) {
        return NRIVAL + 1;
    }
    int p = 1;
    for (int i = 0; i < NRIVAL; i++) {
        if (W.rv[i].fin >= 0.0f && W.rv[i].fin < W.fin) {
            p++;
        }
    }
    return p;
}

const event_def_t ev_swim = {
    .key = "swim", .rules = 1,
    .state = &W, .state_size = sizeof(W), .replay_secs = 6.0f,
    .name = "SWIM 200 M",
    .how = {"TILT TO SWIM THE BALL", "AROUND THE POOL", "WALLS SLOW YOU DOWN", "8 LAPS - EITHER WAY"},
    .lower_better = true,
    .unit = "S",
    .pts_zero = 70.0f,
    .pts_ref = 22.0f,
    .start = start,
    .update = update,
    .render = render,
    .result = result,
    .place = place,
};
