/*
 * Event 4: SKATEBOARD — drop in, balance down the big ramp, pop off the
 * kicker, then land tricks in the air.
 *
 *  1. Ride: bumps knock your balance; tilt left/right to stay over the board.
 *     Wobbling bleeds speed, too far over = WIPEOUT.
 *  2. Pop: flick the board UP at the lip of the kicker (beeps + cue). Perfect
 *     timing = biggest air.
 *  3. Air: tilt rolls the ball (like high diving) into trick circles; hold to
 *     land a trick. Be in the LAND ring at touchdown, or it's SKETCHY / BAIL.
 * Three runs, best counts, slow-motion replay after each.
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
#include "replay.h"

static const char *TAG = "skate";

#define RUNS       3
#define PPM        22.0f
#define CAM_X      160.0f
#define CAM_Y      330.0f
#define DROP_END   16.0f       /* bottom of the big ramp */
#define KICK_START 32.0f
#define LIP_X      37.0f
#define KICK_H     2.4f
#define DROP_H     12.0f
#define POP_WIN    4.5f        /* metres before the lip where a pop counts (~0.35 s) */
#define POP_PERF   0.4f        /* last 40% of the window (nearest the lip) is PERFECT */
#define POP_LATE   0.15f       /* s after leaving the lip where a tap still pops (LATE) */
#define POP_EARLY  3.0f        /* m before the window where a tap is a wasted early pop */
#define NTRICK     4
#define HOLD_T     0.38f
#define CIRCLE_R   46.0f
#define TRK_CX    240.0f
#define TRK_CY    265.0f
#define TRK_RAD   112.0f
#define LAND_R     42.0f
#define BALL_K     2600.0f
#define ROLL_SIGN  (-1.0f)      /* same feel as high diving */
#define PITCH_SIGN 1.0f

typedef struct {
    const char *name;
    float value;
} trick_t;

static const trick_t TRICKS[NTRICK] = {
    {"KICKFLIP", 5.0f}, {"360", 7.0f}, {"HEEL", 5.0f}, {"GRAB", 4.0f},
};

typedef enum { PH_READY, PH_RIDE, PH_AIR, PH_LAND, PH_REPLAY, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t;
    int run;
    float best;
    float run_score[RUNS];
    float roll0, pitch0;
    /* ride */
    float x, h, v;              /* metres along the course, height, speed */
    float bal, bal_v;           /* balance: 0 = centred, |1| = falling */
    float bump_t;
    float pop_q;                /* 0..1 pop timing quality */
    bool popped, cued, warned;
    cue_approach_t appr;
    /* air */
    float vx, vy, air_t;
    float bx, by, bvx, bvy;
    int cur;
    float prog;
    bool landed_visit;
    int count[NTRICK];
    float score;
    float trick_rot;            /* board / rider spin for the drawing */
    float camh;
    float rec_t;                /* continuous clock for the replay */
    const char *msg;
    float msg_t;
    uint16_t msg_col;
    float rumble_snd;
} K;

/* ---------- course ---------- */

static float course_h(float x)
{
    if (x < 0.0f) {
        return DROP_H;
    }
    if (x < DROP_END) {
        return 0.5f * DROP_H * (1.0f + cosf(3.14159f * x / DROP_END));
    }
    if (x < KICK_START) {
        return 0.0f;
    }
    if (x < LIP_X) {
        const float u = (x - KICK_START) / (LIP_X - KICK_START);
        return KICK_H * u * u;
    }
    return 0.0f;   /* landing flat after the kicker */
}

static float course_slope(float x)
{
    return (course_h(x + 0.05f) - course_h(x - 0.05f)) / 0.1f;
}

static inline float sx_of(float x)
{
    return CAM_X + (x - K.x) * PPM;
}

static inline float sy_of(float h)
{
    return CAM_Y - (h - K.camh) * PPM;
}

static void msg(const char *m, uint16_t c, float t)
{
    K.msg = m;
    K.msg_col = c;
    K.msg_t = t;
}

static void circle_pos(int i, float *x, float *y)
{
    const float a = (-90.0f + 90.0f * i + 45.0f) * 0.0174533f;
    *x = TRK_CX + cosf(a) * TRK_RAD;
    *y = TRK_CY + sinf(a) * TRK_RAD;
}

static void new_run(void)
{
    K.ph = PH_READY;
    K.t = 0.0f;
    K.x = -2.0f;
    K.h = DROP_H;
    K.v = 0.0f;
    K.bal = K.bal_v = 0.0f;
    K.bump_t = 0.8f;
    K.pop_q = 0.0f;
    K.popped = K.cued = K.warned = false;
    K.cur = -1;
    K.prog = 0.0f;
    K.landed_visit = false;
    memset(K.count, 0, sizeof(K.count));
    K.score = 0.0f;
    K.trick_rot = 0.0f;
    K.camh = DROP_H;
    K.rec_t = 0.0f;
    replay_clear();
    msg("HOLD STILL", C_WHITE, 99.0f);
}

static void start(void)
{
    memset(&K, 0, sizeof(K));
    K.best = -1.0f;
    new_run();
}

static void end_run(const char *m, uint16_t c)
{
    msg(m, c, 99.0f);
    K.ph = PH_LAND;
    K.t = 0.0f;
    audio_set_water_level(0.0f);
    ESP_LOGI(TAG, "run %d: %.1f pts", K.run + 1, K.score);
}

/* ---------- ride: balance + speed ---------- */

static void ride(float dt, bool tap)
{
    /* balance is an unstable pendulum: bumps push it, your tilt pushes back */
    const float r = ROLL_SIGN * (motion_roll() - K.roll0);
    K.bump_t -= dt;
    if (K.bump_t <= 0.0f) {
        K.bump_t = 0.8f + arena_frand() * 0.9f;
        K.bal_v += (arena_frand() - 0.5f) * (0.5f + 0.03f * K.v);   /* small bumps */
    }
    /* barely tippy, strong correction from your tilt, well damped */
    K.bal_v += (0.6f * K.bal - 13.0f * r - 3.5f * K.bal_v) * dt;
    K.bal += K.bal_v * dt;
    if (K.run == 0) {
        K.bal = arena_clampf(K.bal, -0.95f, 0.95f);   /* practice run: can't fall */
    }
    if (fabsf(K.bal) > 0.8f && !K.warned) {
        K.warned = true;
        cue(CUE_HEARTBEAT);   /* felt warning: you're about to go over */
    } else if (fabsf(K.bal) < 0.5f) {
        K.warned = false;
    }
    if (fabsf(K.bal) >= 1.25f) {
        K.score = 0.0f;
        board_haptic_rumble(400, 1.0f);
        audio_play(SND_SCRAPE, 0.7f);
        end_run("WIPEOUT!", C_RED);
        return;
    }

    /* speed along the course: gravity on the slope minus rolling + wobble losses */
    const float th = atanf(course_slope(K.x));
    const float a = -9.81f * sinf(th) - (0.2f + 0.004f * K.v * K.v + 3.0f * fabsf(K.bal));
    K.v = fmaxf(K.x < 0.0f ? 1.5f : 0.5f, K.v + a * dt);
    K.x += K.v * cosf(th) * dt;
    K.h = course_h(K.x);
    audio_set_water_level(arena_clampf(K.v / 14.0f, 0.0f, 1.0f) * 0.2f);   /* wind */
    arena_rumble(&K.rumble_snd, K.v / 14.0f, dt);   /* wheels */

    /* pop: tap the screen near the lip (keeps the board steady for the air tricks) */
    const float to_lip = LIP_X - K.x;
    const float cue_at = 0.25f * K.v;
    cue_approach(&K.appr, to_lip - cue_at, 10.0f, dt);
    if (!K.cued && to_lip <= cue_at) {
        K.cued = true;
        cue(CUE_TAP);
    }
    /* taps far from the kicker are ignored; just before the window they waste the pop */
    if (!K.popped && tap && to_lip <= POP_WIN + POP_EARLY) {
        K.popped = true;
        if (to_lip <= POP_WIN) {
            const float u = to_lip / POP_WIN;   /* 0 at the lip, 1 at the start of the window */
            K.pop_q = u <= POP_PERF ? 1.0f : 1.0f - (u - POP_PERF) / (1.0f - POP_PERF) * 0.55f;
        } else {
            K.pop_q = 0.0f;
        }
        msg(K.pop_q >= 0.99f ? "PERFECT POP!" : (K.pop_q > 0.0f ? "POP!" : "TOO EARLY"),
            K.pop_q >= 0.99f ? C_GREEN : (K.pop_q > 0.0f ? C_YELLOW : C_ORANGE), 1.0f);
        audio_play(SND_CLACK, 0.8f);
    }
    if (K.x >= LIP_X) {
        /* airborne off the lip */
        const float lip = atanf(course_slope(LIP_X - 0.05f));
        K.vx = K.v * cosf(lip);
        K.vy = K.v * sinf(lip) + 2.4f * K.pop_q;
        K.ph = PH_AIR;
        K.t = 0.0f;
        K.air_t = 0.0f;
        K.bx = TRK_CX;
        K.by = TRK_CY;
        K.bvx = K.bvy = 0.0f;
        board_vibrate(60);
    }
}

/* ---------- air: ball steers into trick circles ---------- */

static void air(float dt, bool tap)
{
    K.air_t += dt;
    if (!K.popped && tap && K.air_t <= POP_LATE) {
        /* a hair late off the lip still pops, just not as high */
        K.popped = true;
        K.pop_q = 0.6f;
        K.vy += 2.4f * K.pop_q;
        msg("LATE POP", C_YELLOW, 1.0f);
        audio_play(SND_CLACK, 0.8f);
    }
    K.x += K.vx * dt;
    K.h += K.vy * dt;
    K.vy -= 9.81f * dt;

    const float ax = ROLL_SIGN * BALL_K * (motion_roll() - K.roll0) + (arena_frand() - 0.5f) * 300.0f;
    const float ay = PITCH_SIGN * BALL_K * (motion_pitch() - K.pitch0) + (arena_frand() - 0.5f) * 300.0f;
    K.bvx = (K.bvx + ax * dt) * expf(-dt * 2.5f);
    K.bvy = (K.bvy + ay * dt) * expf(-dt * 2.5f);
    K.bx = arena_clampf(K.bx + K.bvx * dt, 20.0f, LCD_W - 20.0f);
    K.by = arena_clampf(K.by + K.bvy * dt, 80.0f, LCD_H - 20.0f);

    int in = -1;
    for (int i = 0; i < NTRICK; i++) {
        float cx, cy;
        circle_pos(i, &cx, &cy);
        if ((K.bx - cx) * (K.bx - cx) + (K.by - cy) * (K.by - cy) <= CIRCLE_R * CIRCLE_R) {
            in = i;
        }
    }
    if (in != K.cur) {
        if (K.cur >= 0 && !K.landed_visit && K.prog > 0.15f) {
            K.score = fmaxf(0.0f, K.score - 2.0f);
            msg("BROKEN -2", C_RED, 0.7f);
            board_vibrate(120);
        }
        K.cur = in;
        K.prog = 0.0f;
        K.landed_visit = false;
    }
    if (K.cur >= 0 && !K.landed_visit) {
        K.prog += dt / HOLD_T;
        K.trick_rot += dt * 14.0f;
        if (K.prog >= 1.0f) {
            const float pts = TRICKS[K.cur].value * (K.count[K.cur] ? 0.5f : 1.0f);
            K.count[K.cur]++;
            K.score += pts;
            K.landed_visit = true;
            K.prog = 0.0f;
            static char buf[20];
            snprintf(buf, sizeof(buf), "%s +%.0f", TRICKS[K.cur].name, pts);
            msg(buf, C_GREEN, 0.7f);
            audio_tone(659.0f, 1318.0f, 130, 0.5f);
            static const uint16_t p[] = {30, 30, 30};
            board_haptic_pattern(p, 3, 0.8f);
        }
    }

    if (K.h <= 0.0f && K.vy < 0.0f) {
        K.h = 0.0f;
        const float d = sqrtf((K.bx - TRK_CX) * (K.bx - TRK_CX) + (K.by - TRK_CY) * (K.by - TRK_CY));
        K.score += 2.0f * K.air_t;   /* air time bonus */
        if (K.cur >= 0 && K.prog > 0.15f) {
            K.score = 0.0f;
            board_haptic_rumble(400, 1.0f);
            audio_play(SND_SCRAPE, 0.7f);
            audio_play(SND_OOH, 0.4f);
            end_run("BAIL!", C_RED);
        } else if (d <= LAND_R) {
            K.score += 3.0f;
            board_haptic_rumble(150, 0.7f);
            audio_play(SND_THUD, 0.8f);
            audio_play(SND_CHEER, 0.45f);
            end_run("LANDED!", C_GREEN);
        } else {
            K.score *= 0.7f;
            board_haptic_rumble(220, 0.9f);
            audio_play_pitch(SND_THUD, 0.8f, 0.85f);
            end_run("SKETCHY", C_ORANGE);
        }
    }
}

/* ---------- pose for the frame ---------- */

static float rider_pose(stick_pose_t *p)
{
    stick_pose_stand(p);
    p->knee[0] = p->knee[1] = 0.6f;
    p->hip[0] = 0.35f;
    p->hip[1] = -0.2f;
    p->sh[0] = 1.3f;     /* arms out for balance */
    p->sh[1] = -1.0f;
    p->hip_dy = 6.0f;
    float rot = -K.bal * 0.6f;
    if (K.ph == PH_AIR) {
        if (K.cur == 3 && K.prog > 0.0f) {   /* grab: crouch, hand to the board */
            p->knee[0] = p->knee[1] = 2.0f;
            p->hip[0] = p->hip[1] = 1.4f;
            p->sh[1] = 0.6f;
            p->elb[1] = 0.2f;
        } else {
            p->knee[0] = p->knee[1] = 1.2f;
            p->hip[0] = p->hip[1] = 0.8f;
        }
        rot = (K.cur == 1 && K.prog > 0.0f) ? -6.2832f * K.prog : 0.0f;   /* the 360 */
    }
    if (K.ph == PH_LAND && K.score <= 0.0f && (K.msg && (K.msg[0] == 'W' || K.msg[0] == 'B'))) {
        /* crashed: flat on the ground */
        p->hip[0] = p->hip[1] = 1.5f;
        p->knee[0] = p->knee[1] = 0.2f;
        rot = -1.4f;
    }
    return rot;
}

static bool update(float dt, const ev_input_t *in)
{
    K.t += dt;
    if (K.msg_t > 0.0f) {
        K.msg_t -= dt;
    }
    switch (K.ph) {
    case PH_READY:
        if (K.t > 0.9f && K.t - dt <= 0.9f) {
            K.roll0 = motion_roll();
            K.pitch0 = motion_pitch();
            msg("TAP TO DROP IN", C_YELLOW, 99.0f);
        }
        if (K.t > 0.9f && (in->tap || in->btn_ai)) {
            K.ph = PH_RIDE;
            K.t = 0.0f;
            K.v = 1.5f;
            msg("BALANCE WITH TILT", C_WHITE, 1.5f);
            audio_tone(500.0f, 300.0f, 120, 0.4f);
        }
        break;
    case PH_RIDE: {
        /* practice run: slow motion inside the pop window so the timing can be learned */
        const float to_lip = LIP_X - K.x;
        const bool window = !K.popped && to_lip >= 0.0f && to_lip <= POP_WIN + 1.0f;
        ride(K.run == 0 && window ? dt * 0.35f : dt, in->tap || in->btn_ai);
        break;
    }
    case PH_AIR:
        air(dt, in->tap || in->btn_ai);
        break;
    case PH_LAND:
        K.v = fmaxf(0.0f, K.v - 6.0f * dt);
        K.x += (K.score > 0.0f ? K.vx : K.v) * dt * 0.5f;
        if (K.t > 2.0f || (K.t > 0.7f && in->tap)) {
            K.run_score[K.run] = K.score;
            if (K.score > K.best) {
                K.best = K.score;
            }
            K.run++;
            K.ph = PH_REPLAY;
            K.t = 0.0f;
            replay_start(0.5f);
        }
        break;
    case PH_REPLAY:
        if (replay_update(dt, in)) {
            if (K.run >= RUNS) {
                K.ph = PH_DONE;
                K.t = 0.0f;
                static char buf[24];
                snprintf(buf, sizeof(buf), "BEST %.1f", K.best);
                msg(buf, C_GOLD, 99.0f);
            } else {
                new_run();
            }
        }
        break;
    case PH_DONE:
        if (K.t > 2.5f || (K.t > 0.8f && (in->tap || in->btn_ai))) {
            return true;
        }
        break;
    }

    /* camera height follows the rider; record the replay */
    K.camh += (K.h - K.camh) * fminf(1.0f, dt * 4.0f);
    if (K.ph == PH_RIDE || K.ph == PH_AIR || (K.ph == PH_LAND && K.t < 1.0f)) {
        stick_pose_t p;
        const float rot = rider_pose(&p);
        K.rec_t += dt;
        replay_rec(K.rec_t, sx_of(K.x), sy_of(K.h) - 50.0f, 0.9f, rot, K.x * PPM, -K.camh * PPM, &p);
    }
    return false;
}

/* ---------- render ---------- */

static void draw_course(void)
{
    gfx_fill_rect(0, 0, LCD_W, LCD_H, RGB(120, 180, 235));
    /* city skyline, parallax */
    for (int k = -1; k < 9; k++) {
        const float px = k * 60.0f - fmodf(K.x * PPM * 0.2f, 60.0f);
        const int bh = 40 + (int)(arena_hash(k + (int)(K.x * 0.2f)) % 70);
        gfx_fill_rect((int)px, 230 - bh, 52, bh + 250, RGB(150, 170, 200));
    }
    /* concrete under the course, one quad per metre */
    const float x0 = K.x - CAM_X / PPM - 1.0f, x1 = K.x + (LCD_W - CAM_X) / PPM + 1.0f;
    for (float x = floorf(x0); x < x1; x += 1.0f) {
        const float ha = course_h(x), hb = course_h(x + 1.0f);
        const float xa = sx_of(x), xb = sx_of(x + 1.0f);
        const float xs[4] = {xa, xb, xb, xa};
        const float ys[4] = {sy_of(ha), sy_of(hb), LCD_H + 2, LCD_H + 2};
        gfx_fill_quad(xs, ys, RGB(150, 150, 158));
        gfx_line(xa, sy_of(ha), xb, sy_of(hb), 3.0f, RGB(90, 90, 100));   /* coping */
    }
    /* the deck at the top and the kicker's back wall */
    const float lx = sx_of(LIP_X);
    gfx_fill_rect((int)lx - 3, (int)sy_of(KICK_H), 4, (int)(sy_of(0.0f) - sy_of(KICK_H)), RGB(90, 90, 100));
    /* POP ZONE painted on the kicker, brightest at the lip, with a TAP flag */
    for (float x = LIP_X - POP_WIN; x < LIP_X; x += 0.2f) {
        const float k = 1.0f - (LIP_X - x) / POP_WIN;
        gfx_line(sx_of(x), sy_of(course_h(x)), sx_of(x + 0.2f), sy_of(course_h(x + 0.2f)), 6.0f,
                 k > 1.0f - POP_PERF ? C_GREEN : RGB(60, 150, 80));
    }
    const float fy = sy_of(KICK_H);
    gfx_fill_rect((int)lx - 2, (int)fy - 46, 3, 46, C_WHITE);
    gfx_fill_rect((int)lx + 1, (int)fy - 46, 30, 16, C_GREEN);
    gfx_text((int)lx + 4, (int)fy - 42, "TAP", 1, C_BLACK);
}

static void draw_rider(void)
{
    stick_pose_t p;
    const float rot = rider_pose(&p);
    const float fx = sx_of(K.x), fy = sy_of(K.h);
    const float slope = K.ph == PH_RIDE ? atanf(course_slope(K.x)) : 0.0f;
    /* skateboard along the slope (spins during flips) */
    const float flip = (K.ph == PH_AIR && K.cur >= 0 && K.cur != 3 && K.prog > 0.0f) ? K.trick_rot : 0.0f;
    const float half = 17.0f, c = cosf(slope), s = sinf(slope);
    const float thick = 3.0f + 2.0f * fabsf(sinf(flip));
    gfx_line(fx - half * c, fy + half * s - 4, fx + half * c, fy - half * s - 4, thick, RGB(200, 60, 40));
    if (fabsf(sinf(flip)) < 0.5f) {
        gfx_fill_circle(fx - 11 * c, fy + 11 * s, 3.0f, C_BLACK);
        gfx_fill_circle(fx + 11 * c, fy - 11 * s, 3.0f, C_BLACK);
    }
    stick_draw_rot(fx, fy - 50.0f, 0.9f, &p, rot + slope * 0.3f, C_YELLOW, C_WHITE);   /* lean into the slope */
}

static void draw_air_overlay(void)
{
    for (int i = 0; i < NTRICK; i++) {
        float cx, cy;
        circle_pos(i, &cx, &cy);
        const bool here = K.cur == i;
        if (K.count[i]) {
            gfx_fill_circle_alpha(cx, cy, CIRCLE_R, C_GREEN, 70);
        }
        if (here && K.prog > 0.0f && !K.landed_visit) {
            gfx_fill_circle_alpha(cx, cy, CIRCLE_R * K.prog, C_YELLOW, 110);
        }
        gfx_ring_alpha(cx, cy, CIRCLE_R, 3.0f, here ? C_YELLOW : C_WHITE, 220);
        gfx_text_c((int)cx, (int)cy - 7, TRICKS[i].name, TRICKS[i].name[3] ? 1 : 2, here ? C_YELLOW : C_WHITE);
    }
    gfx_ring_alpha(TRK_CX, TRK_CY, LAND_R, 3.0f, C_CYAN, 220);
    gfx_text_c((int)TRK_CX, (int)TRK_CY - 4, "LAND", 1, C_CYAN);
    gfx_fill_circle(K.bx, K.by, 11.0f, C_BLACK);
    gfx_fill_circle(K.bx, K.by, 9.0f, C_GOLD);
}

static void render(void)
{
    char buf[32];
    if (K.ph == PH_REPLAY) {
        snprintf(buf, sizeof(buf), "%.1f PTS", K.run_score[K.run - 1]);
        replay_render(buf);
        return;
    }
    draw_course();
    draw_rider();
    if (K.ph == PH_AIR) {
        draw_air_overlay();
    }
    if (arena_rows(0, 80)) {
        gfx_text(16, 12, "SKATEBOARD", 2, C_WHITE);
        snprintf(buf, sizeof(buf), "RUN %d/%d", K.run < RUNS ? K.run + 1 : RUNS, RUNS);
        gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 12, buf, 2, C_WHITE);
        snprintf(buf, sizeof(buf), "%.0f PTS", K.score);
        gfx_text(16, 34, buf, 2, C_GOLD);
        if (K.ph == PH_RIDE) {
            /* balance meter */
            gfx_fill_rect(140, 36, 200, 12, C_DARK);
            gfx_fill_rect(210, 36, 60, 12, RGB(40, 110, 60));
            const int bx = 240 + (int)(arena_clampf(K.bal, -1.0f, 1.0f) * 100.0f);
            gfx_fill_rect(bx - 3, 32, 6, 20, fabsf(K.bal) > 0.8f ? C_RED : C_WHITE);
            snprintf(buf, sizeof(buf), "%.0f KM/H", K.v * 3.6f);
            gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 34, buf, 2, C_WHITE);
            /* pop timing bar: marker slides towards the green window at the lip */
            const float to_lip = LIP_X - K.x;
            if (to_lip < 12.0f && !K.popped) {
                const int x0 = 40, w = 400, y = 60;
                const float span = 12.0f;
                gfx_fill_rect(x0 - 2, y - 2, w + 4, 18, C_DARK);
                const int g0 = x0 + (int)(w * (span - POP_WIN) / span);
                gfx_fill_rect(g0, y, x0 + w - g0, 14, RGB(40, 110, 60));
                gfx_fill_rect(x0 + w - (int)(w * POP_PERF * POP_WIN / span), y, (int)(w * POP_PERF * POP_WIN / span), 14, C_GREEN);
                const int mx = x0 + (int)(w * arena_clampf((span - to_lip) / span, 0.0f, 1.0f));
                gfx_fill_rect(mx - 3, y - 5, 6, 24, C_WHITE);
            }
        } else if (K.ph == PH_AIR) {
            snprintf(buf, sizeof(buf), "AIR %.1f S", K.air_t);
            gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 34, buf, 2, C_CYAN);
        } else if (K.best >= 0.0f) {
            snprintf(buf, sizeof(buf), "BEST %.1f", K.best);
            gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 34, buf, 2, C_GOLD);
        }
    }
    if (K.ph == PH_RIDE && !K.popped) {
        const float to_lip = LIP_X - K.x;
        if (to_lip >= 0.0f && to_lip <= POP_WIN && ((int)(K.t * 8.0f) & 1)) {
            gfx_text_c(240, 150, "TAP!", 6, C_GREEN);
        } else if (K.run == 0 && to_lip > POP_WIN && to_lip < 8.0f) {
            gfx_text_c(240, 150, "GET READY TO TAP", 2, C_WHITE);
        }
    }
    if (K.ph == PH_RIDE && K.run == 0 && K.t < 3.0f) {
        gfx_text_c(240, 190, "PRACTICE RUN", 2, C_CYAN);
    }
    if (K.msg && K.msg_t > 0.0f) {
        gfx_text_c(240, K.ph == PH_AIR ? 66 : 110, K.msg, K.ph == PH_LAND || K.ph == PH_DONE ? 4 : 3, K.msg_col);
    }
    if (K.ph == PH_LAND && K.t > 0.4f) {
        snprintf(buf, sizeof(buf), "RUN %.1f PTS", K.score);
        gfx_text_c(240, 160, buf, 3, C_YELLOW);
    }
}

static float result(void)
{
    return K.best;
}

const event_def_t ev_skate = {
    .name = "SKATEBOARD",
    .how = {"TILT L/R TO BALANCE", "TAP AT THE LIP TO POP", "ROLL BALL TO TRICKS", "LAND IN THE CENTRE"},
    .lower_better = false,
    .unit = "PTS",
    .pts_zero = 3.0f,
    .pts_ref = 22.0f,
    .start = start,
    .update = update,
    .render = render,
    .result = result,
};
