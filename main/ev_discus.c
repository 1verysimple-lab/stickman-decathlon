/*
 * Event 4: DISCUS: shake to spin up, then PUNCH to throw.
 *
 * 1. Shake the board as fast as you can: the thrower spins faster and faster
 *    in the circle (spin meter).
 * 2. After 3.5 turns (or 6 s) you get the THROW buzz + whoosh: you have about
 *    a second to give the board one hard punch / push.
 * 3. The mark = spin score + punch score; then the throw plays out.
 * Three attempts, best counts. No punch in time = foul.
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

static const char *TAG = "discus";

#define PPM        7.0f
#define CAM_X      120.0f
#define GROUND_Y   404.0f
#define TURNS      3.5f      /* spin turns before the throw buzz (~3 s flat out) */
#define SPIN_MAX_T 6.0f      /* ...or this many seconds, whichever first */
#define TURN_RATE  2.6f      /* turns per second at full spin */
#define PUNCH_WIN  1.0f      /* seconds after the buzz to punch */
#define PUNCH_DEAD 0.08f     /* ignore the first moment (still shaking) */
#define PUNCH_G    2.6f      /* a punch must beat this */
#define PUNCH_TOP  7.0f      /* this hard (g) = full punch score */

typedef enum { PH_READY, PH_SPIN, PH_PUNCH, PH_RELEASE, PH_FLIGHT, PH_LAND, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t;
    attempts_t att;
    float spin;          /* 0..1 spin speed */
    float angle;         /* thrower facing, radians (turns * 2pi) */
    float turns;
    float spin_score, punch_score;   /* 0..1 each */
    float punch_peak;
    bool punching;
    float punch_t;
    float mark, apex, flight_T;
    float bx, by, cam;
    bool foul;
    float dust_t;
    struct { float x, y, life; } dust[12];
    int dust_i;
    float last_turn;
    const char *msg;
    uint16_t msg_col;
    float msg_t;
    stick_ribbon_t rib;           /* headband ribbon */
    float fdt;                    /* last frame time (ribbon physics runs on the first strip) */
} Q;

static inline float sx_of(float d)
{
    return CAM_X + (d - Q.cam) * PPM;
}

static void msg(const char *m, uint16_t c, float t)
{
    Q.msg = m;
    Q.msg_col = c;
    Q.msg_t = t;
}

static void new_attempt(void)
{
    Q.ph = PH_READY;
    Q.t = 0.0f;
    Q.cam = 0.0f;
    Q.foul = false;
    Q.spin = Q.angle = Q.turns = 0.0f;
    Q.spin_score = Q.punch_score = 0.0f;
    Q.punching = false;
    Q.last_turn = 0.0f;
    msg("GET READY TO SHAKE", C_WHITE, 99.0f);
}

static void start(void)
{
    memset(&Q, 0, sizeof(Q));
    new_attempt();
}

static void foul(const char *why)
{
    Q.foul = true;
    Q.ph = PH_LAND;
    Q.t = 0.0f;
    msg(why, C_RED, 99.0f);
    audio_play(SND_WHISTLE, 0.7f);
    audio_play(SND_OOH, 0.4f);
    board_vibrate(250);
}

static void release(void)
{
    /* the two halves add up: spin is worth up to 42 m, the punch up to 24 m */
    Q.punch_score = arena_clampf((Q.punch_peak - PUNCH_G) / (PUNCH_TOP - PUNCH_G), 0.0f, 1.0f);
    Q.mark = 6.0f + 42.0f * powf(Q.spin_score, 1.2f) + 24.0f * powf(Q.punch_score, 0.8f);
    Q.mark *= 1.0f + 0.02f * arena_wind();   /* the discus glides: wind matters most here */
    Q.apex = Q.mark * 0.16f;
    Q.flight_T = 1.1f + Q.mark / 32.0f;
    Q.ph = PH_RELEASE;
    Q.t = 0.0f;
    msg(NULL, C_WHITE, 0.0f);
    audio_play_pitch(SND_WHOOSH, 0.8f, 0.85f + 0.3f * Q.punch_score);
    board_haptic_rumble(220, 0.9f);
    ESP_LOGI(TAG, "throw: spin %.2f punch %.2fg (%.2f) -> %.2f m", Q.spin_score, Q.punch_peak, Q.punch_score, Q.mark);
}

static bool update(float dt, const ev_input_t *in)
{
    Q.t += dt;
    Q.fdt = dt;
    if (Q.msg_t > 0.0f && Q.msg_t < 90.0f) {
        Q.msg_t -= dt;
    }
    for (int i = 0; i < 12; i++) {
        if (Q.dust[i].life > 0.0f) {
            Q.dust[i].life -= dt;
            Q.dust[i].y -= 18.0f * dt;
        }
    }
    float dyn, up;
    motion_take_peaks(&dyn, &up);

    switch (Q.ph) {
    case PH_READY:
        if (Q.t > 1.2f) {
            Q.ph = PH_SPIN;
            Q.t = 0.0f;
            msg("SHAKE! SHAKE! SHAKE!", C_YELLOW, 1.2f);
            audio_tone(880.0f, 1320.0f, 120, 0.5f);
            board_vibrate(80);
        }
        break;

    case PH_SPIN: {
        /* spin speed follows how hard you shake, with a bit of inertia */
        const float target = tanhf(motion_shake_rate() / 11.0f);
        Q.spin += (target - Q.spin) * fminf(1.0f, dt * (target > Q.spin ? 2.2f : 1.2f));
        Q.turns += (0.35f + 0.65f * Q.spin) * TURN_RATE * dt * (0.25f + 0.75f * Q.spin);
        Q.angle = Q.turns * 6.28318f;
        /* one whoosh per turn, pitched by speed */
        if (floorf(Q.turns) > Q.last_turn) {
            Q.last_turn = floorf(Q.turns);
            audio_play_pitch(SND_WHOOSH, 0.25f + 0.3f * Q.spin, 0.7f + 0.5f * Q.spin);
        }
        /* feet scuffing the circle */
        Q.dust_t -= dt;
        if (Q.dust_t <= 0.0f && Q.spin > 0.2f) {
            Q.dust_t = 0.12f - 0.08f * Q.spin;
            Q.dust[Q.dust_i].x = (arena_frand() - 0.5f) * 30.0f;
            Q.dust[Q.dust_i].y = GROUND_Y - 2.0f;
            Q.dust[Q.dust_i].life = 0.5f;
            Q.dust_i = (Q.dust_i + 1) % 12;
        }
        if (Q.turns >= TURNS || Q.t >= SPIN_MAX_T) {
            Q.spin_score = Q.spin;
            Q.ph = PH_PUNCH;
            Q.t = 0.0f;
            msg("PUNCH!", C_GREEN, 99.0f);
            cue(CUE_THROW);
        }
        break;
    }

    case PH_PUNCH:
        /* keep turning on momentum while you get ready to punch */
        Q.turns += Q.spin * TURN_RATE * 0.8f * dt;
        Q.angle = Q.turns * 6.28318f;
        if (!Q.punching && Q.t > PUNCH_DEAD && dyn > PUNCH_G) {
            Q.punching = true;
            Q.punch_t = 0.0f;
            Q.punch_peak = dyn;
        } else if (Q.punching) {
            Q.punch_peak = fmaxf(Q.punch_peak, dyn);
            Q.punch_t += dt;
            if (Q.punch_t > 0.12f) {
                release();
            }
        } else if (Q.t > PUNCH_WIN) {
            foul("TOO LATE!");
        }
        break;

    case PH_RELEASE:
        /* the unwind: 0.35 s of the throwing action, then the disc flies */
        if (Q.t > 0.35f) {
            Q.ph = PH_FLIGHT;
            Q.t = 0.0f;
        }
        break;

    case PH_FLIGHT: {
        const float u = fminf(1.0f, Q.t / Q.flight_T);
        Q.bx = Q.mark * u;
        Q.by = 1.6f * (1.0f - u) + 4.0f * Q.apex * u * (1.0f - u);
        Q.cam = fmaxf(0.0f, Q.bx - 12.0f);
        if (u >= 1.0f) {
            Q.ph = PH_LAND;
            Q.t = 0.0f;
            audio_play_pitch(SND_THUD, 0.9f, 1.1f);
            board_vibrate(70);
            static char buf[16];
            snprintf(buf, sizeof(buf), "%.2f M", Q.mark);
            msg(buf, C_YELLOW, 99.0f);
            if (Q.mark > 50.0f) {
                audio_play(SND_CHEER, 0.4f);
            }
        }
        break;
    }

    case PH_LAND:
        if (Q.t > 2.4f || (Q.t > 0.8f && in->tap)) {
            attempts_add(&Q.att, Q.foul ? -1.0f : Q.mark);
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
                msg(buf, C_GOLD, 99.0f);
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

/* ---------- drawing ---------- */

static void draw_meter(int x, int y, int w, float k, const char *label, uint16_t col)
{
    const int nseg = 16, gap = 2, sw = (w - (nseg - 1) * gap) / nseg;
    for (int i = 0; i < nseg; i++) {
        const float lo = (float)i / nseg;
        const uint16_t c = lo >= 0.8f ? C_GOLD : (lo >= 0.5f ? C_YELLOW : col);
        gfx_fill_rect(x + i * (sw + gap), y, sw, 12, k > lo ? c : RGB(30, 40, 50));
    }
    gfx_text(x, y + 16, label, 1, C_WHITE);
}

static void render(void)
{
    char buf[32];
    arena_stadium(Q.cam * PPM, Q.ph >= PH_FLIGHT, Q.t);
    gfx_fill_rect(0, ARENA_GROUND_TOP, LCD_W, LCD_H - ARENA_GROUND_TOP, C_GRASS);

    /* the circle, the cage, distance lines */
    const float xc = sx_of(0.0f);
    gfx_fill_ellipse(xc, GROUND_Y + 2, 34, 7, RGB(150, 150, 155));
    gfx_fill_ellipse(xc, GROUND_Y + 2, 30, 5, RGB(120, 120, 128));
    for (int k = -1; k <= 1; k += 2) {
        gfx_fill_rect((int)(xc + k * 44) - 1, (int)GROUND_Y - 120, 3, 122, RGB(90, 90, 100));
    }
    gfx_fill_rect_alpha((int)xc - 44, (int)GROUND_Y - 120, 88, 120, RGB(200, 200, 210), 25);
    for (int m = 10; m <= 80; m += 10) {
        const float x = sx_of((float)m);
        if (x < -30 || x > LCD_W + 30) {
            continue;
        }
        gfx_fill_rect((int)x - 1, ARENA_GROUND_TOP + 30, 2, LCD_H - ARENA_GROUND_TOP - 30, C_LINE);
        snprintf(buf, sizeof(buf), "%dM", m);
        gfx_text((int)x + 4, 446, buf, 2, C_WHITE);
    }

    for (int i = 0; i < 12; i++) {
        if (Q.dust[i].life > 0.0f) {
            gfx_fill_circle_alpha(xc + Q.dust[i].x, Q.dust[i].y, 3.0f + (0.5f - Q.dust[i].life) * 10.0f,
                                  RGB(200, 190, 160), (uint8_t)(Q.dust[i].life * 300.0f));
        }
    }

    /* the thrower: spinning = arms out and swapping as he turns, low crouch */
    stick_pose_t p;
    stick_pose_stand(&p);
    const bool spinning = Q.ph == PH_SPIN || Q.ph == PH_PUNCH || Q.ph == PH_READY;
    const float c = cosf(Q.angle), sn = sinf(Q.angle);
    if (spinning) {
        p.sh[1] = 1.57f * c;
        p.sh[0] = -1.57f * c;
        p.elb[0] = p.elb[1] = 0.0f;
        p.hip[0] = 0.25f * sn;
        p.hip[1] = -0.25f * sn;
        p.knee[0] = p.knee[1] = 0.5f;
        p.hip_dy = 6.0f;
        p.lean = 0.1f;
    } else if (Q.ph == PH_RELEASE) {
        /* unwind: the throwing arm sweeps from behind to high in front */
        const float k = fminf(1.0f, Q.t / 0.35f);
        p.sh[1] = -1.8f + 3.6f * k;
        p.sh[0] = 1.0f - 1.8f * k;
        p.lean = 0.35f * k;
        p.hip[1] = 0.4f * k;
        p.knee[1] = 0.3f;
    } else if (Q.ph == PH_FLIGHT || (Q.ph == PH_LAND && !Q.foul)) {
        p.sh[1] = 1.9f;
        p.sh[0] = -1.0f;
        p.lean = 0.3f;
        p.hip[1] = 0.4f;
    } else if (Q.ph == PH_DONE && attempts_best(&Q.att) >= 0.0f) {
        stick_pose_celebrate(&p, Q.t);
    }
    const float ax = sx_of(0.0f);
    const float bob = spinning ? fabsf(sn) * 3.0f * Q.spin : 0.0f;

    /* the disc's path: a wide flat orbit around him, brighter the faster he spins */
    const uint16_t disc = RGB(230, 200, 60);
    float hx, hy;
    stick_hand(ax, GROUND_Y + bob, 1.0f, &p, 1, &hx, &hy);
    const float ox = ax + sn * 52.0f, oy = GROUND_Y - 52.0f + c * 9.0f;
    const bool behind = c < 0.0f;
    if (spinning && Q.spin > 0.15f) {
        gfx_ring_alpha(ax, GROUND_Y - 52.0f, 52.0f, 2.0f + 3.0f * Q.spin, C_WHITE, (uint8_t)(40 + 120 * Q.spin));
    }
    if (spinning && behind) {
        gfx_line(hx, hy, ox, oy, 2.0f, RGB(255, 230, 200));
        gfx_fill_ellipse(ox, oy, 8, 3, disc);
    }
    arena_target_line(sx_of(arena_target()), GROUND_Y);
    stick_shadow(ax, GROUND_Y, 1.0f);
    if (gfx_clip_y0() == 0) {
        const float air = spinning ? -c * Q.spin * 320.0f : 0.0f;   /* flung out against the turn */
        stick_ribbon_follow(&Q.rib, ax, GROUND_Y + bob, 1.0f, &p, air, -fabsf(sn) * Q.spin * 60.0f, Q.fdt);
    }
    stick_style(stick_player_band(), &Q.rib);
    stick_draw(ax, GROUND_Y + bob, 1.0f, &p, stick_player_body(), C_WHITE);
    if (spinning && !behind) {
        gfx_line(hx, hy, ox, oy, 2.0f, RGB(255, 230, 200));
        gfx_fill_ellipse(ox, oy, 8, 3, disc);
    }
    if (Q.ph == PH_RELEASE) {
        gfx_fill_ellipse(hx, hy, 8, 3, disc);
    } else if (Q.ph == PH_FLIGHT) {
        gfx_fill_ellipse(sx_of(Q.bx), GROUND_Y - Q.by * PPM * 3.0f, 8, 2 + 2 * fabsf(sinf(Q.t * 20.0f)), disc);
    } else if ((Q.ph == PH_LAND || Q.ph == PH_DONE) && !Q.foul) {
        const float lx = sx_of(Q.mark);
        gfx_fill_ellipse(lx, GROUND_Y - 3, 8, 3, disc);
        gfx_fill_rect((int)lx - 1, (int)GROUND_Y - 34, 2, 30, C_WHITE);
        gfx_fill_rect((int)lx + 1, (int)GROUND_Y - 34, 14, 9, C_RED);
    }

    /* HUD */
    if (arena_rows(0, 130)) {
        gfx_text(16, 12, "DISCUS", 3, C_WHITE);
        attempts_draw(&Q.att);
        if (Q.ph == PH_SPIN || Q.ph == PH_PUNCH) {
            draw_meter(16, 48, 200, Q.ph == PH_SPIN ? Q.spin : Q.spin_score, "SPIN", C_GREEN);
            snprintf(buf, sizeof(buf), "TURN %.1f/%.1f", fminf(Q.turns, TURNS), TURNS);
            gfx_text(16, 82, buf, 2, C_WHITE);
        } else if (Q.ph >= PH_RELEASE && Q.ph <= PH_LAND && !Q.foul) {
            draw_meter(16, 48, 200, Q.spin_score, "SPIN", C_GREEN);
            draw_meter(16, 80, 200, Q.punch_score, "PUNCH", C_ORANGE);
            if (Q.ph == PH_FLIGHT) {
                snprintf(buf, sizeof(buf), "%.1f M", Q.bx);
                gfx_text(230, 50, buf, 3, C_YELLOW);
            }
        }
    }
    if (Q.msg && Q.msg_t > 0.0f) {
        const bool punch = Q.ph == PH_PUNCH;
        if (!punch || ((int)(Q.t * 10.0f) & 1) == 0) {
            gfx_text_c(240, 156, Q.msg, punch ? 6 : (Q.ph == PH_SPIN ? 3 : 4), Q.msg_col);
        }
    }
    if (Q.ph == PH_PUNCH) {
        /* the window running out */
        const float k = 1.0f - fminf(1.0f, Q.t / PUNCH_WIN);
        gfx_fill_rect(140, 214, 200, 8, C_DARK);
        gfx_fill_rect(140, 214, (int)(200 * k), 8, k > 0.3f ? C_GREEN : C_RED);
    }
}

static float result(void)
{
    return attempts_best(&Q.att);
}

const event_def_t ev_discus = {
    .key = "discus", .rules = 1,
    .state = &Q, .state_size = sizeof(Q),
    .name = "DISCUS",
    .how = {"SHAKE AS FAST AS YOU CAN", "TO SPIN UP - ON THE BUZZ", "GIVE IT ONE HARD PUNCH!", "SPIN + PUNCH = DISTANCE"},
    .lower_better = false, .unit = "M", .pts_zero = 8.0f, .pts_ref = 60.0f,
    .start = start, .update = update, .render = render, .result = result,
};
