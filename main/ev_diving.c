/*
 * Event 6: HIGH DIVING (50 m) — steer a ball into trick circles during the fall.
 *
 * Tilt rolls the ball like a marble (it keeps moving until you tilt back to
 * stop it), with a little air turbulence. Five trick circles around the
 * screen: hold the ball inside one to perform that trick (~0.45 s). Slipping
 * out mid-trick breaks it (-2). Repeating a trick scores half. In the last
 * moments the ENTRY circle lights up in the middle: be in it at the splash for
 * a clean entry; hitting the water mid-trick is a SMACK. ~4.8 s of air time
 * ("movie" gravity; a real 50 m fall is 3.2 s). Three dives, best counts, each followed by
 * a slow-motion replay.
 *
 * Harder tricks have smaller circles and score more. Chaining tricks pays a
 * route bonus: the next circle round the ring is a LINK (+1), the far side is
 * a CROSS (+3), and every new trick after the second adds a COMBO bonus.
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
#include "rewind.h"
#include "replay.h"
#include "trophies.h"

static const char *TAG = "diving";

#define HEIGHT      50.0f
#define PPM_Y       8.0f        /* px per metre of fall */
#define DIVER_Y     170.0f      /* screen y the camera keeps the diver at */
#define DIVES       3
#define NTRICK      5
#define HOLD_T      0.38f       /* hold in a circle to land the trick */
#define CIRCLE_R    56.0f       /* the biggest trick circle */
#define LINK_PTS    1.0f        /* chain to the neighbouring circle */
#define CROSS_PTS   3.0f        /* chain across the ring */
#define COMBO_PTS   2.0f        /* per new trick after the second */
#define TRK_CX     240.0f
#define TRK_CY     262.0f
#define TRK_RAD    125.0f
#define ENTRY_R     40.0f
#define ENTRY_WIN   0.7f        /* entry circle shows for the last 0.7 s */
#define BALL_K      3600.0f     /* px/s^2 per unit of tilt (sine) */
#define BALL_FRIC   3.5f        /* higher = stops where you put it */
#define G_DIVE      4.8f        /* "movie" gravity: ~4.8 s of hang time for tricks */
#define PITCH_SIGN  1.0f
#define ROLL_SIGN   (-1.0f)     /* Blues: left/right was reversed */
#define TURBULENCE  350.0f
#define NSPLASH     40

typedef struct {
    const char *name;
    float value;
    float rot;          /* rotation added by the trick (rad, negative = forward) */
    float r;            /* circle radius: harder trick = smaller target */
} trick_t;

/* round the ring from the top, clockwise */
static const trick_t TRICKS[NTRICK] = {
    {"TUCK",  4.0f, -6.2832f, 50.0f},
    {"PIKE",  5.0f, -6.2832f, 45.0f},
    {"TWIST", 7.0f,  0.0f,    39.0f},
    {"FLIP",  8.0f, -6.2832f, 33.0f},
    {"SWAN",  3.0f,  0.0f,    56.0f},
};

typedef enum { PH_READY, PH_AIR, PH_SPLASH, PH_REPLAY, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t;
    int dive;                   /* dives done */
    float best;
    float dive_score[DIVES];
    float roll0, pitch0;
    float bx, by, bvx, bvy;     /* ball */
    float h, x;                 /* diver height above water (m), screen x */
    float air_t;                /* total air time for this dive */
    float rot_base;             /* rotation banked from finished/broken tricks */
    int cur;                    /* trick circle the ball is in, -1 none */
    float prog;                 /* 0..1 progress of the current trick */
    bool landed_this_visit;
    int count[NTRICK];
    int last_trick;             /* the previous trick landed this dive (-1 none) */
    int distinct;               /* different tricks landed this dive */
    float score;
    float entry_bonus;
    bool smack;
    float judges[3];
    struct { float x, y, vx, vy, life; } spl[NSPLASH];
    const char *msg;
    float msg_t;
    uint16_t msg_col;
    stick_ribbon_t rib;           /* headband ribbon */
    float launch;                 /* >0: crouching to jump (s) */
    float ghost_rot[2];           /* previous frames, for the smear */
    stick_pose_t ghost_p[2];
    float fdt;                    /* last frame time (ribbon physics runs on the first strip) */
} V;

static void circle_pos(int i, float *x, float *y)
{
    const float a = (-90.0f + 72.0f * i) * 0.0174533f;
    *x = TRK_CX + cosf(a) * TRK_RAD;
    *y = TRK_CY + sinf(a) * TRK_RAD;
}

static void msg(const char *m, uint16_t c, float t)
{
    V.msg = m;
    V.msg_col = c;
    V.msg_t = t;
}

static void new_dive(void)
{
    V.ph = PH_READY;
    V.t = 0.0f;
    V.bx = TRK_CX;
    V.by = TRK_CY;
    V.bvx = V.bvy = 0.0f;
    V.h = HEIGHT;
    V.x = 150.0f;
    V.rot_base = 0.0f;
    V.cur = -1;
    V.prog = 0.0f;
    V.landed_this_visit = false;
    memset(V.count, 0, sizeof(V.count));
    V.last_trick = -1;
    V.distinct = 0;
    V.score = 0.0f;
    V.entry_bonus = 0.0f;
    V.smack = false;
    /* fall from rest (plus a small hop): h = 50 + 1.2 t - g t^2 / 2 */
    V.air_t = (1.2f + sqrtf(1.2f * 1.2f + 2.0f * G_DIVE * HEIGHT)) / G_DIVE;
    replay_clear();
    msg("HOLD STILL", C_WHITE, 99.0f);
}

static void start(void)
{
    memset(&V, 0, sizeof(V));
    V.best = -1.0f;
    new_dive();
}

/* Diver pose + rotation for the moment: neutral fall, or the trick in progress. */
static float diver_pose(stick_pose_t *p)
{
    stick_pose_stand(p);
    const float u = arena_clampf(V.t / V.air_t, 0.0f, 1.0f);
    /* neutral: arms overhead, rotating smoothly from upright to head-first */
    const float s = u * u * (3.0f - 2.0f * u);
    float rot = V.rot_base - 3.14159f * s;
    p->sh[0] = p->sh[1] = 3.0f;
    p->elb[0] = p->elb[1] = 0.0f;
    if (V.ph == PH_READY) {
        /* on the edge: a slow breath with the arms, then the wind-up after the tap */
        p->sh[0] = p->sh[1] = 0.1f + 0.15f * sinf(V.t * 2.5f);
        p->head = 0.35f;   /* looking down at the water */
        if (V.launch > 0.0f) {
            const float k = arena_clampf(V.launch / 0.35f, 0.0f, 1.0f);
            const float e = k * k * (3.0f - 2.0f * k);
            p->hip[0] = p->hip[1] = 1.1f * e;
            p->knee[0] = p->knee[1] = 1.9f * e;
            p->lean = 0.55f * e;
            p->sh[0] = p->sh[1] = 0.1f - 1.3f * e;   /* arms swung back */
            p->hip_dy = 18.0f * e;
        }
        return 0.0f;
    }
    p->head = 0.25f;   /* eyes on the water */
    if (V.cur >= 0 && V.prog > 0.0f) {
        const float k = V.prog;
        switch (V.cur) {
        case 0:   /* tuck: knees to chest */
            p->hip[0] = p->hip[1] = 2.3f;
            p->knee[0] = p->knee[1] = 2.5f;
            p->sh[0] = p->sh[1] = 1.3f;
            p->elb[0] = p->elb[1] = 1.4f;
            break;
        case 1:   /* pike: legs straight, reach for the toes */
            p->hip[0] = p->hip[1] = 1.7f;
            p->sh[0] = p->sh[1] = 1.5f;
            p->lean = 0.4f;
            break;
        case 2:   /* twist: arms wrapped, limbs swapping sides as he turns */
            p->sh[0] = 0.4f + 2.4f * (0.5f + 0.5f * sinf(k * 12.566f));
            p->sh[1] = 0.4f + 2.4f * (0.5f - 0.5f * sinf(k * 12.566f));
            p->elb[0] = p->elb[1] = 2.4f;
            break;
        case 3:   /* layout flip: straight body, arms at the sides */
            p->sh[0] = p->sh[1] = 0.1f;
            break;
        default:  /* swan: arms spread, back arched */
            p->sh[0] = 1.6f;
            p->sh[1] = 1.4f;
            p->lean = -0.35f;
            p->hip[0] = p->hip[1] = -0.2f;
            break;
        }
        rot += TRICKS[V.cur].rot * k;
    } else if (u > 0.86f) {
        /* last moment: snap into a straight "pencil" for the entry, hands
         * locked overhead, head tucked between the arms */
        const float k = arena_clampf((u - 0.86f) / 0.08f, 0.0f, 1.0f);
        p->sh[0] = p->sh[1] = 3.0f + 0.1f * k;
        p->hip[0] = p->hip[1] = 0.0f;
        p->knee[0] = p->knee[1] = 0.0f;
        p->lean = 0.0f;
        p->head = 0.25f + 0.25f * k;
        const float target = -3.14159f + 6.28318f * roundf((rot + 3.14159f) / 6.28318f);
        rot += (target - rot) * k;   /* straight head-first */
    }
    return rot;
}

static void splash(float strength)
{
    for (int i = 0; i < NSPLASH; i++) {
        V.spl[i].x = V.x;
        V.spl[i].y = 0.0f;
        const bool column = i & 1;   /* half go straight up as a column */
        V.spl[i].vx = (arena_frand() - 0.5f) * (column ? 40.0f : 170.0f) * strength;
        V.spl[i].vy = (column ? 300.0f + arena_frand() * 260.0f : 110.0f + arena_frand() * 220.0f) * strength;
        V.spl[i].life = 0.6f + arena_frand() * 0.6f;
    }
}

static void enter_water(void)
{
    /* clean entry: in the ENTRY circle and not mid-trick */
    const float d = sqrtf((V.bx - TRK_CX) * (V.bx - TRK_CX) + (V.by - TRK_CY) * (V.by - TRK_CY));
    if (V.cur >= 0 && V.prog > 0.15f) {
        V.smack = true;
        V.entry_bonus = -4.0f;
        msg("SMACK!", C_RED, 2.0f);
    } else if (d <= ENTRY_R) {
        V.entry_bonus = 6.0f * (1.0f - 0.6f * d / ENTRY_R);
        msg(V.entry_bonus > 5.0f ? "RIP ENTRY!" : "CLEAN ENTRY", C_GREEN, 2.0f);
    } else if (d > 120.0f) {
        V.entry_bonus = -3.0f;
        msg("BELLY FLOP", C_ORANGE, 2.0f);
    } else {
        V.entry_bonus = 0.0f;
        msg("SPLASH", C_WHITE, 2.0f);
    }
    V.score = fmaxf(0.0f, V.score + V.entry_bonus);
    const float s = V.smack ? 1.6f : (V.entry_bonus > 3.0f ? 0.35f : 1.0f);
    splash(s);
    audio_play_pitch(SND_SPLASH_BIG, V.entry_bonus > 3.0f ? 0.45f : 1.0f, V.smack ? 0.8f : (V.entry_bonus > 3.0f ? 1.3f : 1.0f));
    board_haptic_rumble(V.smack ? 400 : 200, V.smack ? 1.0f : 0.6f);
    audio_set_water_level(0.0f);
    /* three judges, each with their own opinion */
    for (int j = 0; j < 3; j++) {
        float c = V.score / 3.2f + (arena_frand() - 0.5f) * 1.0f;
        V.judges[j] = roundf(arena_clampf(c, 0.0f, 10.0f) * 2.0f) / 2.0f;
    }
    ESP_LOGI(TAG, "dive %d: tricks+entry = %.1f (entry %.1f)", V.dive + 1, V.score, V.entry_bonus);
}

static void ball_update(float dt)
{
    /* marble physics: tilt accelerates, friction slows, turbulence nudges */
    const float ax = ROLL_SIGN * BALL_K * (motion_roll() - V.roll0) + (arena_frand() - 0.5f) * TURBULENCE;
    const float ay = PITCH_SIGN * BALL_K * (motion_pitch() - V.pitch0) + (arena_frand() - 0.5f) * TURBULENCE;
    V.bvx += ax * dt;
    V.bvy += ay * dt;
    const float fr = expf(-dt * BALL_FRIC);
    V.bvx *= fr;
    V.bvy *= fr;
    V.bx += V.bvx * dt;
    V.by += V.bvy * dt;
    /* keep it inside the play area (bounce off the rim) */
    const float dx = V.bx - TRK_CX, dy = V.by - TRK_CY;
    const float d = sqrtf(dx * dx + dy * dy), lim = TRK_RAD + CIRCLE_R + 20.0f;
    if (d > lim) {
        const float nx = dx / d, ny = dy / d;
        V.bx = TRK_CX + nx * lim;
        V.by = TRK_CY + ny * lim;
        const float vn = V.bvx * nx + V.bvy * ny;
        V.bvx -= 1.6f * vn * nx;
        V.bvy -= 1.6f * vn * ny;
    }
}

static void trick_update(float dt)
{
    int in = -1;
    for (int i = 0; i < NTRICK; i++) {
        float cx, cy;
        circle_pos(i, &cx, &cy);
        if ((V.bx - cx) * (V.bx - cx) + (V.by - cy) * (V.by - cy) <= TRICKS[i].r * TRICKS[i].r) {
            in = i;
        }
    }
    if (in != V.cur) {
        /* left a circle: mid-trick = broken */
        if (V.cur >= 0 && !V.landed_this_visit && V.prog > 0.15f) {
            V.score = fmaxf(0.0f, V.score - 2.0f);
            V.rot_base += TRICKS[V.cur].rot * V.prog;   /* stuck at an awkward angle */
            msg("BROKEN -2", C_RED, 0.8f);
            audio_play(SND_OOH, 0.35f);
            board_vibrate(150);
        }
        V.cur = in;
        V.prog = 0.0f;
        V.landed_this_visit = false;
    }
    if (V.cur >= 0 && !V.landed_this_visit) {
        V.prog += dt / HOLD_T;
        if (V.prog >= 1.0f) {
            const trick_t *tr = &TRICKS[V.cur];
            const bool fresh = V.count[V.cur] == 0;
            const float pts = tr->value * (fresh ? 1.0f : 0.5f);
            /* route bonus: how far round the ring from the last trick */
            float bonus = 0.0f;
            const char *route = NULL;
            if (V.last_trick >= 0 && V.last_trick != V.cur) {
                const int d = (V.cur - V.last_trick + NTRICK) % NTRICK;
                const int steps = d < NTRICK - d ? d : NTRICK - d;   /* 1 = neighbour, 2 = across */
                bonus = steps >= 2 ? CROSS_PTS : LINK_PTS;
                route = steps >= 2 ? "CROSS" : "LINK";
            }
            if (fresh) {
                V.distinct++;
                if (V.distinct >= 3) {
                    bonus += COMBO_PTS * (V.distinct - 2);
                    trophy_note(NOTE_DIVE_COMBO3);
                }
            }
            V.count[V.cur]++;
            V.last_trick = V.cur;
            V.score += pts + bonus;
            V.rot_base += tr->rot;
            V.prog = 0.0f;
            V.landed_this_visit = true;
            static char buf[32];
            if (V.distinct >= 3 && fresh) {
                snprintf(buf, sizeof(buf), "%s +%.0f COMBO x%d!", tr->name, pts + bonus, V.distinct);
            } else if (route) {
                snprintf(buf, sizeof(buf), "%s +%.0f %s!", tr->name, pts + bonus, route);
            } else {
                snprintf(buf, sizeof(buf), "%s +%.0f", tr->name, pts);
            }
            msg(buf, bonus >= CROSS_PTS ? C_GOLD : C_GREEN, 0.9f);
            int done = 0;
            for (int i = 0; i < NTRICK; i++) {
                done += V.count[i] ? 1 : 0;
            }
            audio_tone(523.25f * powf(1.1225f, (float)done * 2.0f), 1046.5f, 140, 0.5f);
            static const uint16_t p[] = {30, 30, 30};
            board_haptic_pattern(p, 3, 0.8f);
        }
    }
}

static bool update(float dt, const ev_input_t *in)
{
    V.t += dt;
    V.fdt = dt;
    if (V.msg_t > 0.0f) {
        V.msg_t -= dt;
    }

    switch (V.ph) {
    case PH_READY:
        if (V.t > 0.9f && V.t - dt <= 0.9f) {
            V.roll0 = motion_roll();
            V.pitch0 = motion_pitch();
            msg("TAP TO DIVE", C_YELLOW, 99.0f);
            audio_tone(880.0f, 880.0f, 60, 0.3f);
        }
        if (V.t > 0.9f && V.launch <= 0.0f && (in->tap || in->btn_ai)) {
            V.launch = 0.001f;   /* crouch + arm swing first */
            V.msg = NULL;
        }
        if (V.launch > 0.0f) {
            V.launch += dt;
            if (V.launch >= 0.35f) {
                V.launch = 0.0f;
                V.ph = PH_AIR;
                V.t = 0.0f;
                audio_play(SND_WHOOSH, 0.6f);
                board_vibrate(60);
            }
        }
        break;

    case PH_AIR: {
        V.h = HEIGHT + 1.2f * V.t - 0.5f * G_DIVE * V.t * V.t;
        V.x = 150.0f + 30.0f * V.t;
        audio_set_water_level(arena_clampf(V.t / V.air_t, 0.0f, 1.0f) * 0.6f);   /* wind rush */
        ball_update(dt);
        trick_update(dt);
        stick_pose_t p;
        const float rot = diver_pose(&p);
        V.ghost_rot[1] = V.ghost_rot[0];
        V.ghost_p[1] = V.ghost_p[0];
        V.ghost_rot[0] = rot;
        V.ghost_p[0] = p;
        replay_rec(V.t, V.x, DIVER_Y, 0.9f, rot, 0.0f, (HEIGHT - V.h) * PPM_Y, &p);
        if (V.t >= V.air_t) {
            V.h = 0.0f;
            enter_water();
            V.ph = PH_SPLASH;
            V.t = 0.0f;
        }
        break;
    }

    case PH_SPLASH:
        for (int i = 0; i < NSPLASH; i++) {
            if (V.spl[i].life > 0.0f) {
                V.spl[i].life -= dt;
                V.spl[i].x += V.spl[i].vx * dt;
                V.spl[i].y += V.spl[i].vy * dt;
                V.spl[i].vy -= 500.0f * dt;
            }
        }
        if (V.t > 2.2f || (V.t > 0.8f && in->tap)) {
            V.dive_score[V.dive] = V.score;
            V.dive++;
            rewind_attempt_done(V.score > V.best);
            if (V.score > V.best) {
                V.best = V.score;
            }
            V.ph = PH_REPLAY;
            V.t = 0.0f;
            replay_start(0.5f);
        }
        break;

    case PH_REPLAY:
        if (replay_update(dt, in)) {
            if (V.dive >= DIVES) {
                V.ph = PH_DONE;
                V.t = 0.0f;
                static char buf[24];
                snprintf(buf, sizeof(buf), "BEST %.1f", V.best);
                msg(buf, C_GOLD, 99.0f);
            } else {
                new_dive();
            }
        }
        break;

    case PH_DONE:
        if (V.t > 2.5f || (V.t > 0.8f && (in->tap || in->btn_ai))) {
            return true;
        }
        break;
    }
    return false;
}

/* ---------- render ---------- */

static void draw_scene(void)
{
    const float fall_px = (HEIGHT - V.h) * PPM_Y;
    gfx_fill_rect(0, 0, LCD_W, LCD_H, RGB(120, 180, 235));
    /* clouds drift up as you fall */
    for (int k = 0; k < 6; k++) {
        const float y = fmodf(80.0f + k * 90.0f - fall_px * 0.4f + 1000.0f, 540.0f) - 30.0f;
        const float x = 40.0f + (arena_hash(k) % 380);
        gfx_fill_ellipse(x, y, 36, 10, RGB(235, 242, 250));
    }
    /* tower: platform at 50 m, column down to the water */
    const float plat_y = DIVER_Y + 48.0f - fall_px;   /* feet level on the platform */
    const float water_y = DIVER_Y + 48.0f + V.h * PPM_Y;
    gfx_fill_rect(40, (int)plat_y, 22, (int)(water_y - plat_y), RGB(120, 120, 130));
    gfx_fill_rect(20, (int)plat_y, 140, 8, RGB(90, 90, 100));
    for (float hm = 10.0f; hm < HEIGHT; hm += 10.0f) {
        const float y = water_y - hm * PPM_Y;
        if (y > -10 && y < LCD_H + 10) {
            char buf[8];
            snprintf(buf, sizeof(buf), "%.0fM", hm);
            gfx_text(68, (int)y - 7, buf, 1, C_WHITE);
        }
    }
    /* water */
    if (water_y < LCD_H) {
        gfx_fill_rect(0, (int)water_y, LCD_W, LCD_H - (int)water_y, RGB(20, 90, 170));
        gfx_fill_rect(0, (int)water_y, LCD_W, 4, RGB(150, 210, 255));
    }
    /* splash */
    for (int i = 0; i < NSPLASH; i++) {
        if (V.spl[i].life > 0.0f) {
            gfx_fill_circle(V.spl[i].x, water_y - V.spl[i].y, 3.5f, RGB(225, 240, 255));
        }
    }
}

static void draw_overlay(void)
{
    const float u = V.air_t > 0.0f ? V.t / V.air_t : 0.0f;
    const bool entry = V.ph == PH_AIR && u > 1.0f - ENTRY_WIN / V.air_t;
    for (int i = 0; i < NTRICK; i++) {
        float cx, cy;
        circle_pos(i, &cx, &cy);
        const bool here = V.cur == i;
        if (V.count[i]) {
            gfx_fill_circle_alpha(cx, cy, TRICKS[i].r, C_GREEN, 70);
        }
        if (here && V.prog > 0.0f && !V.landed_this_visit) {
            gfx_fill_circle_alpha(cx, cy, TRICKS[i].r * V.prog, C_YELLOW, 110);
        }
        gfx_ring_alpha(cx, cy, TRICKS[i].r, 3.0f, here ? C_YELLOW : C_WHITE, 220);
        gfx_text_c((int)cx, (int)cy - 12, TRICKS[i].name, 2, here ? C_YELLOW : C_WHITE);
        char pv[8];
        snprintf(pv, sizeof(pv), "%.0f", TRICKS[i].value * (V.count[i] ? 0.5f : 1.0f));
        gfx_text_c((int)cx, (int)cy + 5, pv, 2, V.count[i] ? C_GREY : C_GOLD);   /* repeats score half */
    }
    gfx_ring_alpha(TRK_CX, TRK_CY, ENTRY_R, entry ? 4.0f : 1.5f, entry ? C_CYAN : C_WHITE, entry ? 240 : 80);
    if (entry) {
        gfx_text_c((int)TRK_CX, (int)TRK_CY - 7, "ENTRY", 2, C_CYAN);
    }
    gfx_fill_circle(V.bx, V.by, 11.0f, C_BLACK);
    gfx_fill_circle(V.bx, V.by, 9.0f, C_GOLD);
}

static void render(void)
{
    char buf[32];
    if (V.ph == PH_REPLAY) {
        snprintf(buf, sizeof(buf), "%.1f PTS", V.dive_score[V.dive - 1]);
        replay_render(buf);
        return;
    }
    draw_scene();

    stick_pose_t p;
    const float rot = diver_pose(&p);
    const uint16_t body = stick_player_body();
    if (V.ph == PH_READY) {
        if (gfx_clip_y0() == 0) {
            stick_ribbon_follow(&V.rib, 150.0f, DIVER_Y + 48.0f, 0.9f, &p, -20.0f, 0.0f, V.fdt);
        }
        stick_style(stick_player_band(), &V.rib);
        stick_draw(150.0f, DIVER_Y + 48.0f, 0.9f, &p, body, C_WHITE);
    } else if (V.ph == PH_AIR) {
        /* smear: fading copies where he was while spinning fast */
        const float spin = fabsf(rot - V.ghost_rot[1]);
        if (spin > 0.18f && V.t > 0.1f) {
            stick_draw_ghost(V.x - 3.0f, DIVER_Y, 0.9f, &V.ghost_p[1], V.ghost_rot[1], body, 60);
            stick_draw_ghost(V.x - 1.5f, DIVER_Y, 0.9f, &V.ghost_p[0], 0.5f * (V.ghost_rot[0] + rot), body, 90);
        }
        if (gfx_clip_y0() == 0) {
            /* falling: the air rushes up past him, so the ribbon streams upwards */
            const float vfall = (G_DIVE * V.t - 1.2f) * PPM_Y;
            stick_ribbon_follow_rot(&V.rib, V.x, DIVER_Y, 0.9f, &p, rot, -30.0f, -vfall, V.fdt);
        }
        stick_style(stick_player_band(), &V.rib);
        stick_draw_rot(V.x, DIVER_Y, 0.9f, &p, rot, body, C_WHITE);
    }

    if (V.ph == PH_AIR || V.ph == PH_READY) {
        draw_overlay();
    }

    if (arena_rows(0, 60)) {
        gfx_text(16, 12, "HIGH DIVING", 2, C_WHITE);
        snprintf(buf, sizeof(buf), "DIVE %d/%d", V.dive < DIVES ? V.dive + 1 : DIVES, DIVES);
        gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 12, buf, 2, C_WHITE);
        snprintf(buf, sizeof(buf), "%.0f PTS", V.score);
        gfx_text(16, 34, buf, 2, C_GOLD);
        if (V.ph == PH_AIR) {
            snprintf(buf, sizeof(buf), "%.0f M", fmaxf(0.0f, V.h));
            gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 34, buf, 2, C_WHITE);
        } else if (V.best >= 0.0f) {
            snprintf(buf, sizeof(buf), "BEST %.1f", V.best);
            gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 34, buf, 2, C_GOLD);
        }
    }
    if (V.ph == PH_SPLASH && V.t > 0.5f) {
        /* judges' cards */
        for (int j = 0; j < 3; j++) {
            const int x = 120 + j * 90;
            gfx_fill_rect(x - 34, 300, 68, 54, C_WHITE);
            snprintf(buf, sizeof(buf), "%.1f", V.judges[j]);
            gfx_text_c(x, 316, buf, 3, C_BLACK);
        }
        snprintf(buf, sizeof(buf), "DIVE %.1f PTS", V.score);
        gfx_text_c(240, 372, buf, 3, C_YELLOW);
    }
    if (V.msg && V.msg_t > 0.0f) {
        gfx_text_c(240, V.ph == PH_AIR ? 72 : 120, V.msg, V.ph == PH_AIR ? 3 : 4, V.msg_col);
    }
}

static float result(void)
{
    return V.best;
}

const event_def_t ev_diving = {
    .key = "dive", .rules = 2,   /* 2: more air, sized circles, route bonuses */
    .state = &V, .state_size = sizeof(V),
    .name = "HIGH DIVING",
    .how = {"TILT TO ROLL THE BALL", "HOLD IT IN A CIRCLE = TRICK", "SMALL = HARD, ACROSS = BONUS", "END IN THE ENTRY RING"},
    .lower_better = false,
    .unit = "PTS",
    .pts_zero = 3.0f,
    .pts_ref = 32.0f,
    .start = start,
    .update = update,
    .render = render,
    .result = result,
};
