/*
 * Kayak Race — tilt the board left/right in rhythm to paddle, race the CPU.
 *
 * Rowing: each alternating tilt past the threshold (left, right, left...) is one
 * stroke. Stroke timing sets its power: the sweet spot is 0.4–0.85 s between
 * strokes ("PERFECT"), which also builds a combo multiplier. Too fast or too
 * slow strokes are weak. The AI and BOOT buttons also work as a paddle.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_random.h"
#include "board.h"
#include "gfx.h"
#include "game.h"
#include "audio.h"
#include "sprites.h"   /* generated from the PNGs in art/ at build time */

static const char *TAG = "kayak";

/* ---------- tuning ---------- */
#define RACE_LEN   200.0f   /* metres */
#define PPM        18.0f    /* pixels per metre */
#define PLAYER_SY  310.0f   /* screen y of the player's boat */
#define LANE_ME    142.0f   /* you: left lane */
#define LANE_CPU   338.0f   /* AI: right lane, same kayak recoloured blue */
#define BUOY_X     240.0f
#define BLADE_X    70.0f    /* paddle blade tip distance from the boat centre */
#define PADDLE_DY  2.0f     /* paddle pivot below sprite centre (the cockpit) */
#define RIVER_L    44
#define RIVER_R    436
#define START_D    4.0f
#define BOW        3.7f     /* half the kayak sprite's length, in metres */
/* Rowing physics (constants tuned in an offline simulation against: ~4 s of heavy
 * pulls to reach 2 m/s, ~12 s to 4 m/s, perfect-rhythm race ~52 s / ~43 s with combo):
 * - water drag grows with v^2, so a still boat barely resists drift but a fast
 *   one fights you — top speed comes from rhythm, not spamming strokes
 * - a stroke is less effective when slow (inertia): first pulls feel heavy
 * - the ideal stroke rhythm is slow from standstill and quickens with speed
 * - each stroke pushes over a pull duration: long at low speed, snappy at top */
#define K_STROKE   1.0f     /* speed added by a perfect stroke at top speed */
#define DRAG_Q     0.05f    /* quadratic water drag */
#define DRAG_L     0.10f    /* linear drag, so a coasting boat comes to rest */
#define VTOP       4.5f     /* "cruising" speed the curves below are scaled to */
#define VMAX       7.0f
/* Tilt needed per stroke grows over the race: small flicks at the start, deep
 * leans by the finish. Values are sin(angle): 0.18 ~ 10 deg, 0.55 ~ 33 deg. */
#define TILT_TH_START 0.18f
#define TILT_TH_END   0.55f
#define TILT_STAGES   4     /* "TILT DEEPER!" warnings at 25/50/75 % */
#define TILT_AXIS  0        /* 0 = accel X, 1 = accel Y (which board axis is "left/right") */
#define TILT_SIGN  1.0f     /* flip to -1 if the paddle moves opposite to your tilt */

/* ---------- colours ---------- */
#define C_WATER  RGB(24, 98, 168)
#define C_RIPPLE RGB(70, 150, 215)
#define C_FOAM   RGB(225, 240, 255)
#define C_GRASS  RGB(46, 125, 50)
#define C_SAND   RGB(214, 190, 120)
#define C_TREE   RGB(27, 94, 32)
#define C_TREE_L RGB(67, 160, 71)
#define C_WHITE  RGB(255, 255, 255)
#define C_BLACK  RGB(0, 0, 0)
#define C_RED    RGB(229, 57, 53)
#define C_YELLOW RGB(255, 202, 40)
#define C_ORANGE RGB(255, 140, 0)
#define C_GREEN  RGB(102, 230, 120)
#define C_LBLUE  RGB(130, 200, 255)
#define C_PANEL  RGB(14, 30, 60)
#define C_DARK   RGB(10, 20, 40)
#define C_GREY   RGB(90, 100, 120)
#define C_SHAFT  RGB(55, 55, 60)
#define C_CPU    RGB(40, 140, 255)
/* Tilt-meter zones match the paddle art: blue left blade, red right blade. */
#define C_BL_ON  RGB(40, 140, 255)
#define C_BL_OFF RGB(25, 55, 95)
#define C_BR_ON  RGB(235, 45, 55)
#define C_BR_OFF RGB(90, 30, 35)

typedef enum { ST_TITLE, ST_COUNT, ST_RACE, ST_FINISH } state_t;

typedef struct {
    float x, d, v, paddle;
    float last_t;   /* time of last stroke */
    int side;       /* side of last stroke: -1 left, 1 right, 0 none */
    float fin;      /* finish time, <0 while racing */
    float pull_left, pull_rate;  /* speed still to be delivered by the current pull */
    uint16_t hull, edge, shirt, helmet, blade;
} boat_t;

typedef struct {
    float x, d, vx, vd, life;
} part_t;

#define NPART 64
static part_t s_part[NPART];

static struct {
    state_t st;
    float t;          /* time in current state */
    float race_t;
    boat_t me, cpu;
    float cam;
    float tilt, center, ax, ay, az;
    float cal_sum;
    int cal_n;
    int menu_side, menu_strokes;
    int combo;
    const char *msg;
    float msg_t;
    uint16_t msg_col;
    int level, winner;
    float cpu_next;
    int cpu_side;
    bool imu_ok;
    int fps;
    int th_stage;
    float deep_t;
    int cue;          /* countdown numbers already buzzed */
    float hold_t;     /* how long a button has been held on the title screen */
    bool hold_done;
} G;

static inline float frand(void)
{
    return (esp_random() & 0xFFFF) / 65535.0f;
}

static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline uint32_t hash(int k)
{
    uint32_t h = (uint32_t)k * 2654435761u;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    return h;
}

/* Current stroke threshold, ramping with the player's race progress. */
static float tilt_th(void)
{
    if (G.st != ST_RACE && G.st != ST_FINISH) {
        return TILT_TH_START;
    }
    float p = clampf(G.me.d / RACE_LEN, 0, 1);
    return TILT_TH_START + (TILT_TH_END - TILT_TH_START) * p;
}

static inline float sy_of(float d)
{
    return PLAYER_SY - (d - G.cam) * PPM;
}

static inline float d_at(float sy)
{
    return G.cam + (PLAYER_SY - sy) / PPM;
}

/* ---------- simulation ---------- */

/* 0 at standstill, 1 at cruising speed. */
static inline float speed_frac(float v)
{
    return clampf(v / VTOP, 0, 1);
}

/* Ideal seconds between strokes: ~1.1 s heavy pulls from rest, ~0.6 s at speed. */
static inline float ideal_interval(float s)
{
    return 1.1f - 0.5f * s;
}

/* How much of a stroke turns into speed: a still boat has to be dragged up to pace. */
static inline float stroke_eff(float s)
{
    return 0.55f + 0.45f * s;
}

/* How long one stroke keeps pushing: long slow pull at rest, short at speed. */
static inline float pull_time(float s)
{
    return 0.45f - 0.30f * s;
}

static void add_pull(boat_t *b, float gain)
{
    b->pull_left += gain;
    b->pull_rate = b->pull_left / pull_time(speed_frac(b->v));
}

static void splash(float x, float d, float dir)
{
    int made = 0;
    for (int i = 0; i < NPART && made < 7; i++) {
        if (s_part[i].life > 0) {
            continue;
        }
        s_part[i] = (part_t) {
            .x = x, .d = d,
            .vx = dir * (30 + frand() * 60) + (frand() - 0.5f) * 40,
            .vd = (frand() - 0.7f) * 3.0f,
            .life = 0.35f + frand() * 0.3f,
        };
        made++;
    }
}

static void init_boat(boat_t *b, float x, uint16_t hull, uint16_t edge, uint16_t shirt, uint16_t helmet)
{
    *b = (boat_t) {
        .x = x, .last_t = -10, .fin = -1,
        .hull = hull, .edge = edge, .shirt = shirt, .helmet = helmet, .blade = RGB(30, 30, 35),
    };
}

static void reset_race(void)
{
    init_boat(&G.me, LANE_ME, C_YELLOW, RGB(150, 105, 0), RGB(30, 136, 229), C_WHITE);
    init_boat(&G.cpu, LANE_CPU, C_RED, RGB(120, 20, 20), RGB(45, 45, 50), C_YELLOW);
    G.cam = 0;
    G.race_t = 0;
    G.combo = 0;
    G.msg = NULL;
    G.winner = 0;
    G.cpu_next = 0.35f;
    G.cpu_side = 1;
    G.th_stage = 0;
    G.deep_t = 0;
    memset(s_part, 0, sizeof(s_part));
}

static void start_countdown(void)
{
    reset_race();
    G.st = ST_COUNT;
    G.t = 0;
    G.cal_sum = 0;
    G.cal_n = 0;
    G.menu_strokes = 0;
    G.menu_side = 0;
    G.cue = 0;
    audio_play(SND_COUNTDOWN, 1.0f);
}

/* Which number the countdown shows, following the voice: 3, 2, 1. */
static int countdown_number(float t)
{
    return t < CUE_2 ? 3 : (t < CUE_1 ? 2 : 1);
}

static void set_msg(const char *m, uint16_t c)
{
    G.msg = m;
    G.msg_col = c;
    G.msg_t = 0.7f;
}

static void player_stroke(int side)
{
    boat_t *b = &G.me;
    const float s = speed_frac(b->v);
    const float dt = G.race_t - b->last_t;
    const float r = dt / ideal_interval(s);   /* 1.0 = right on the beat */
    /* Haptic pull follows the physics: a still boat is a long heavy drag
     * (~550 ms), a boat at speed is a short light catch (~70 ms). */
    const int pull_ms = (int)(550 - 480 * s);
    float pw;
    if (dt > 2.5f) {
        pw = 0.8f;
        set_msg("PULL!", C_WHITE);
        G.combo = 0;
        board_haptic_pull(pull_ms, 1.0f);
    } else if (r < 0.4f) {
        pw = 0.25f;
        set_msg("TOO FAST", C_ORANGE);
        G.combo = 0;
        board_haptic_pull(pull_ms / 4, 0.25f);   /* blade slips: weak, short */
    } else if (r < 0.7f) {
        pw = 0.75f;
        set_msg("GOOD", C_LBLUE);
        board_haptic_pull(pull_ms * 3 / 4, 0.7f);
    } else if (r <= 1.35f) {
        pw = 1.0f;
        set_msg("PERFECT", C_GREEN);
        G.combo++;
        board_haptic_pull(pull_ms, 1.0f);
    } else if (r <= 2.0f) {
        pw = 0.8f;
        set_msg("GOOD", C_LBLUE);
        board_haptic_pull(pull_ms * 3 / 4, 0.8f);
    } else {
        pw = 0.6f;
        set_msg("TOO SLOW", C_ORANGE);
        G.combo = 0;
        board_haptic_pull(pull_ms, 0.6f);
    }
    float mult = 1.0f + 0.03f * (G.combo > 10 ? 10 : G.combo);
    add_pull(b, K_STROKE * pw * mult * stroke_eff(s));
    /* Heavy pulls from rest splash big; quick strokes at speed are lighter. */
    audio_play(SND_SPLASH, (1.0f - 0.45f * s) * (0.6f + 0.4f * pw));
    b->last_t = G.race_t;
    b->side = side;
    splash(b->x + side * BLADE_X, b->d, (float)side);   /* at the blade tip */
}

static void cpu_update(float dt)
{
    boat_t *b = &G.cpu;
    if (G.race_t >= G.cpu_next && (b->fin < 0 || G.race_t - b->fin < 1.5f)) {
        /* Same physics as the player. Level ladder (simulated 200 m times):
         * L1 ~76 s, L3 ~65 s, L5 ~55 s (near-perfect rhythm), L7 ~46 s, L8 ~44 s (needs combos). */
        const float s = speed_frac(b->v);
        float tempo = fmaxf(0.94f, 1.18f - 0.035f * (G.level - 1));
        float power = fminf(1.12f, 0.84f + 0.04f * (G.level - 1));
        float gap = b->d - G.me.d;
        if (gap > 12) {
            power *= 0.92f;
        } else if (gap < -12) {
            power *= 1.06f;
        }
        float interval = ideal_interval(s) * tempo;
        add_pull(b, K_STROKE * power * stroke_eff(s));
        G.cpu_side = -G.cpu_side;
        splash(b->x + G.cpu_side * BLADE_X, b->d, (float)G.cpu_side);
        /* Rival's splashes: quieter, and fade out as it gets far away. */
        audio_play(SND_SPLASH, 0.3f * clampf(1.0f - fabsf(gap) / 18.0f, 0, 1));
        G.cpu_next = G.race_t + interval + (frand() - 0.5f) * 0.12f;
    }
    b->paddle += (G.cpu_side * 0.8f - b->paddle) * fminf(1, dt * 12);
}

static void physics(boat_t *b, float dt)
{
    if (b->pull_left > 0) {
        float a = fminf(b->pull_left, b->pull_rate * dt);
        b->v += a;
        b->pull_left -= a;
    }
    b->v -= (DRAG_Q * b->v * b->v + DRAG_L * b->v) * dt;
    b->v = clampf(b->v, 0, VMAX);
    b->d += b->v * dt;
}

static void read_tilt(float dt)
{
    float ax, ay, az;
    if (board_imu_read(&ax, &ay, &az)) {
        G.ax = ax;
        G.ay = ay;
        G.az = az;
        float g = sqrtf(ax * ax + ay * ay + az * az);
        if (g > 0.3f) {
            float raw = TILT_SIGN * (TILT_AXIS ? ay : ax) / g;
            G.tilt += (raw - G.tilt) * fminf(1, dt * 15);
        }
    }
}

/* Alternating threshold crossing: returns -1/1 for a new stroke, 0 otherwise. */
static int detect_stroke(float rel, int last_side, bool btn)
{
    if (btn) {
        return last_side == -1 ? 1 : -1;
    }
    const float th = tilt_th();
    if (rel < -th && last_side != -1) {
        return -1;
    }
    if (rel > th && last_side != 1) {
        return 1;
    }
    return 0;
}

static void update(float dt)
{
    G.t += dt;
    read_tilt(dt);
    float rel = G.tilt - G.center;
    bool btn = board_button_pressed();

    switch (G.st) {
    case ST_TITLE: {
        /* Slowly follow whatever angle the player holds, so any grip works. */
        G.center += (G.tilt - G.center) * fminf(1, dt * 0.5f);

        /* Hold a button 1.5 s to toggle vibration. A short press still counts as a stroke,
         * so cancel the stroke count when the hold turns into a toggle. */
        if (board_button_down()) {
            G.hold_t += dt;
            if (G.hold_t > 1.5f && !G.hold_done) {
                G.hold_done = true;
                board_haptics_enable(!board_haptics_enabled());
                board_vibrate(200);   /* felt only when turning it back on */
                G.menu_strokes = 0;
                G.menu_side = 0;
            }
        } else {
            G.hold_t = 0;
            G.hold_done = false;
        }

        int s = detect_stroke(rel, G.menu_side, btn);
        if (s) {
            G.menu_side = s;
            G.menu_strokes++;
            board_vibrate(20);
            audio_play(SND_SPLASH, 0.5f);
        }
        if (G.menu_strokes >= 2) {
            start_countdown();
        }
        break;
    }
    case ST_COUNT: {
        G.cal_sum += G.tilt;
        G.cal_n++;
        /* A tick on the hand for each spoken number. */
        int shown = 4 - countdown_number(G.t);   /* 1, 2, 3 as "3", "2", "1" appear */
        if (shown > G.cue) {
            G.cue = shown;
            board_vibrate(30);
        }
        if (G.t >= CUE_ROW) {
            G.center = G.cal_n ? G.cal_sum / G.cal_n : G.tilt;
            G.st = ST_RACE;
            G.t = 0;
            board_vibrate(150);
        }
        break;
    }
    case ST_RACE:
    case ST_FINISH: {
        G.race_t += dt;
        int s = detect_stroke(rel, G.me.side, btn);
        if (s) {
            player_stroke(s);
            if (G.st == ST_FINISH && G.t > 3.0f) {
                G.menu_strokes++;
            }
        }
        if (G.st == ST_FINISH && G.t > 3.0f && (G.menu_strokes >= 4 || btn)) {
            if (G.winner == 1) {
                G.level++;
            }
            start_countdown();
            break;
        }
        cpu_update(dt);
        physics(&G.me, dt);
        physics(&G.cpu, dt);
        float target = clampf(rel / (tilt_th() * 1.5f), -1, 1);
        G.me.paddle += (target - G.me.paddle) * fminf(1, dt * 20);

        int stage = (int)(clampf(G.me.d / RACE_LEN, 0, 0.999f) * TILT_STAGES);
        if (G.st == ST_RACE && stage > G.th_stage) {
            G.th_stage = stage;
            G.deep_t = 1.6f;
            board_vibrate(90);
        }

        if (G.me.fin < 0 && G.me.d + BOW >= RACE_LEN) {
            G.me.fin = G.race_t;
            if (!G.winner) {
                G.winner = 1;
            }
        }
        if (G.cpu.fin < 0 && G.cpu.d + BOW >= RACE_LEN) {
            G.cpu.fin = G.race_t;
            if (!G.winner) {
                G.winner = 2;
            }
        }
        if (G.st == ST_RACE && G.winner) {
            G.st = ST_FINISH;
            G.t = 0;
            G.menu_strokes = 0;
            board_vibrate(G.winner == 1 ? 400 : 150);
            /* Finish horn: full blast when you take it, softer when the CPU does. */
            audio_play(SND_HORN, G.winner == 1 ? 0.55f : 0.3f);
        }
        break;
    }
    }

    for (int i = 0; i < NPART; i++) {
        part_t *p = &s_part[i];
        if (p->life > 0) {
            p->life -= dt;
            p->x += p->vx * dt;
            p->d += p->vd * dt;
            p->vx *= 1.0f - fminf(1, dt * 4);
        }
    }
    if (G.msg_t > 0) {
        G.msg_t -= dt;
    }
    if (G.deep_t > 0) {
        G.deep_t -= dt;
    }
    G.cam = G.me.d;
}

/* ---------- rendering ---------- */

static void draw_world(void)
{
    gfx_fill_rect(0, 0, RIVER_L - 6, LCD_H, C_GRASS);
    gfx_fill_rect(RIVER_L - 6, 0, 6, LCD_H, C_SAND);
    gfx_fill_rect(RIVER_L, 0, RIVER_R - RIVER_L, LCD_H, C_WATER);
    gfx_fill_rect(RIVER_R, 0, 6, LCD_H, C_SAND);
    gfx_fill_rect(RIVER_R + 6, 0, LCD_W - RIVER_R - 6, LCD_H, C_GRASS);

    float dmin = d_at(gfx_clip_y1()) - 1.0f;
    float dmax = d_at(gfx_clip_y0()) + 1.0f;

    /* ripples drifting past */
    for (int k = (int)floorf(dmin / 1.6f); k <= (int)ceilf(dmax / 1.6f); k++) {
        uint32_t h = hash(k);
        int x = RIVER_L + 6 + (int)(h % (RIVER_R - RIVER_L - 40));
        int w = 10 + (int)((h >> 9) % 22);
        gfx_fill_rect(x, (int)sy_of(k * 1.6f), w, 2, C_RIPPLE);
    }

    /* lane buoys */
    for (int k = (int)floorf(dmin / 4.0f); k <= (int)ceilf(dmax / 4.0f); k++) {
        if (k < 0 || k * 4.0f > RACE_LEN) {
            continue;
        }
        gfx_fill_circle(BUOY_X, sy_of(k * 4.0f), 5, (k & 1) ? C_RED : C_WHITE);
    }

    /* distance marks every 50 m */
    for (int m = 50; m < RACE_LEN; m += 50) {
        float sy = sy_of((float)m);
        if (sy > -20 && sy < LCD_H + 20) {
            char buf[8];
            snprintf(buf, sizeof(buf), "%dM", m);
            gfx_fill_rect(RIVER_L, (int)sy, 30, 2, C_LBLUE);
            gfx_text(RIVER_L + 4, (int)sy - 18, buf, 2, C_LBLUE);
        }
    }

    /* start line */
    gfx_fill_rect(RIVER_L, (int)sy_of(START_D) - 2, RIVER_R - RIVER_L, 4, C_WHITE);

    /* finish line: checkered band + poles */
    float fy = sy_of(RACE_LEN);
    if (fy > -80 && fy < LCD_H + 30) {
        const int sq = 14;
        for (int i = 0; RIVER_L + i * sq < RIVER_R; i++) {
            for (int r = 0; r < 2; r++) {
                int w = (RIVER_L + (i + 1) * sq > RIVER_R) ? RIVER_R - (RIVER_L + i * sq) : sq;
                gfx_fill_rect(RIVER_L + i * sq, (int)fy - sq * 2 + r * sq, w, sq, ((i + r) & 1) ? C_BLACK : C_WHITE);
            }
        }
        gfx_fill_rect(RIVER_L - 10, (int)fy - 60, 5, 60, C_GREY);
        gfx_fill_rect(RIVER_R + 5, (int)fy - 60, 5, 60, C_GREY);
        const float fx[4] = {RIVER_L - 5, RIVER_L + 22, RIVER_L + 22, RIVER_L - 5};
        const float fyv[4] = {fy - 60, fy - 52, fy - 46, fy - 40};
        gfx_fill_quad(fx, fyv, C_RED);
        gfx_text_c(240, (int)fy - 70, "FINISH", 4, C_WHITE);
    }
}

static void draw_trees(void)
{
    float dmin = d_at(gfx_clip_y1()) - 3.0f;
    float dmax = d_at(gfx_clip_y0()) + 3.0f;
    for (int k = (int)floorf(dmin / 3.5f); k <= (int)ceilf(dmax / 3.5f); k++) {
        for (int side = 0; side < 2; side++) {
            uint32_t h = hash(k * 2 + 11 + side);
            if ((h & 3) == 0) {
                continue;
            }
            float r = 15 + (h >> 4) % 10;
            float x = side ? (LCD_W - 10 - (float)((h >> 8) % 18)) : (10 + (float)((h >> 8) % 18));
            float sy = sy_of(k * 3.5f) + (float)((h >> 16) % 24);
            gfx_fill_circle(x, sy, r, C_TREE);
            gfx_fill_circle(x - r * 0.25f, sy - r * 0.25f, r * 0.6f, C_TREE_L);
        }
    }
}

/* A kayak from Blues' art: the paddler frame follows the lean (upright / left /
 * right), and the paddle sprite rotates so the dipping blade swings back. */
static void draw_kayak(const boat_t *b, const sprite_t *upright, const sprite_t *lean_l, const sprite_t *lean_r)
{
    const float sy = sy_of(b->d);
    const float hl = spr_kayak_player.h * 0.5f;   /* half length */
    if (sy + hl + 80 < gfx_clip_y0() || sy - hl - 30 > gfx_clip_y1()) {
        return;
    }
    const float cx = b->x;

    if (b->v > 0.4f) {
        const float L = fminf(80, b->v * 14);
        gfx_line(cx - 9, sy + hl - 18, cx - 9 - L * 0.35f, sy + hl + L, 3, C_FOAM);
        gfx_line(cx + 9, sy + hl - 18, cx + 9 + L * 0.35f, sy + hl + L, 3, C_FOAM);
        gfx_line(cx - 3, sy - hl + 2, cx - 15, sy - hl + 26, 2, C_FOAM);
        gfx_line(cx + 3, sy - hl + 2, cx + 15, sy - hl + 26, 2, C_FOAM);
    }

    const sprite_t *frame = b->paddle < -0.35f ? lean_l : (b->paddle > 0.35f ? lean_r : upright);
    gfx_sprite(frame, cx, sy);
    gfx_sprite_rot(&spr_paddle, cx, sy + PADDLE_DY, b->paddle * 0.55f);
}

/* AI kayak counts as out of view once it's mostly off the top or bottom: the HUD
 * arrow takes over. */
static bool cpu_on_screen(float sy)
{
    return sy > -40 && sy < LCD_H + 40;
}

static void draw_particles(void)
{
    for (int i = 0; i < NPART; i++) {
        const part_t *p = &s_part[i];
        if (p->life > 0) {
            gfx_fill_circle(p->x, sy_of(p->d), 1.5f + p->life * 7, C_FOAM);
        }
    }
}

static void draw_meter(float rel, int next)
{
    const int y = 446, h = 18, xl = 90, cx = 240;
    const int tz = (int)(tilt_th() * 150);
    gfx_fill_rect(xl - 4, y - 4, 308, h + 8, C_DARK);
    gfx_fill_rect(xl, y, 150 - tz, h, next <= 0 ? C_BL_ON : C_BL_OFF);
    gfx_fill_rect(cx + tz, y, 150 - tz, h, next >= 0 ? C_BR_ON : C_BR_OFF);
    gfx_text(xl - 26, y + 2, "L", 2, C_WHITE);
    gfx_text(xl + 300 + 14, y + 2, "R", 2, C_WHITE);
    int px = cx + (int)(clampf(rel, -1, 1) * 150);
    gfx_fill_rect(px - 4, y - 8, 8, h + 16, C_WHITE);
}

/* Beat bar: fills from the last stroke; the green band is the PERFECT window,
 * which drifts left (quicker beat) as the boat gets up to speed. */
static void draw_rhythm(void)
{
    const int x = 90, w = 300, y = 428, h = 7;
    const float r = (G.race_t - G.me.last_t) / ideal_interval(speed_frac(G.me.v));
    gfx_fill_rect(x, y, w, h, C_DARK);
    const int g0 = x + (int)(0.70f / 2 * w), g1 = x + (int)(1.35f / 2 * w);
    gfx_fill_rect(g0, y, g1 - g0, h, RGB(40, 110, 60));
    const int fx = x + (int)(clampf(r / 2, 0, 1) * w);
    gfx_fill_rect(x, y + 2, fx - x, h - 4, (r >= 0.70f && r <= 1.35f) ? C_GREEN : C_LBLUE);
}

static void draw_hud(void)
{
    char buf[32];
    float rel = G.tilt - G.center;

    /* progress bar */
    gfx_fill_rect(70, 14, 340, 12, C_DARK);
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < 2; j++) {
            gfx_fill_rect(412 + i * 6, 14 + j * 6, 6, 6, ((i + j) & 1) ? C_BLACK : C_WHITE);
        }
    }
    gfx_fill_circle(70 + 340 * clampf(G.cpu.d / RACE_LEN, 0, 1), 20, 8, C_CPU);
    gfx_fill_circle(70 + 340 * clampf(G.me.d / RACE_LEN, 0, 1), 20, 8, C_YELLOW);

    if (G.st == ST_RACE || G.st == ST_FINISH) {
        float t = G.me.fin >= 0 ? G.me.fin : G.race_t;
        snprintf(buf, sizeof(buf), "%.1f", t);
        gfx_text(18, 38, buf, 3, C_WHITE);
        snprintf(buf, sizeof(buf), "LV %d", G.level);
        gfx_text(LCD_W - 18 - gfx_text_width(buf, 3), 38, buf, 3, C_YELLOW);
        snprintf(buf, sizeof(buf), "%.1f M/S", G.me.v);
        gfx_text(18, 412, buf, 2, C_WHITE);

        /* Rival out of view: your arrow art pinned to the edge, pointing at it. */
        float csy = sy_of(G.cpu.d);
        float gap = G.cpu.d - G.me.d;
        if (!cpu_on_screen(csy)) {
            if (csy <= -40) {
                gfx_sprite(&spr_cpu_arrow, LANE_CPU, 84);
                snprintf(buf, sizeof(buf), "+%.0fM", gap);
                gfx_text_c(LANE_CPU, 104, buf, 2, C_CPU);
            } else {
                gfx_sprite_rot(&spr_cpu_arrow, LANE_CPU, 384, 3.14159265f);
                snprintf(buf, sizeof(buf), "%.0fM", gap);
                gfx_text_c(LANE_CPU, 352, buf, 2, C_CPU);
            }
        }

        if (G.st == ST_RACE) {
            if (G.msg && G.msg_t > 0) {
                gfx_text_c(240, 110, G.msg, 4, G.msg_col);
            }
            if (G.combo >= 3) {
                snprintf(buf, sizeof(buf), "COMBO X%d", G.combo);
                gfx_text_c(240, 150, buf, 2, C_YELLOW);
            }
            if (G.deep_t > 0 && ((int)(G.deep_t * 6) & 1) == 0) {
                gfx_text_c(240, 180, "TILT DEEPER!", 3, C_ORANGE);
            }
            if (G.t >= 0.9f && G.race_t < 10.0f && G.me.v < 1.5f) {
                gfx_text_c(240, 212, "LONG SLOW PULLS", 2, C_WHITE);
            }
            draw_rhythm();
            draw_meter(rel, -G.me.side);
        }
    } else {
        draw_meter(rel, G.st == ST_TITLE ? -G.menu_side : 0);
    }
}

static void draw_overlay(void)
{
    char buf[40];
    switch (G.st) {
    case ST_TITLE:
        gfx_fill_rect(50, 70, 380, 290, C_PANEL);
        gfx_fill_rect(50, 70, 380, 4, C_YELLOW);
        gfx_text_c(240, 92, "KAYAK", 7, C_YELLOW);
        gfx_text_c(240, 152, "RACE", 7, C_WHITE);
        gfx_text_c(240, 222, "TILT LEFT + RIGHT", 2, C_LBLUE);
        gfx_text_c(240, 246, "IN RHYTHM TO PADDLE", 2, C_LBLUE);
        if (((int)(G.t * 2.5f) & 1) == 0) {
            gfx_text_c(240, 284, "ROW TO START", 3, C_GREEN);
        }
        gfx_text_c(240, 326, G.imu_ok ? "OR PRESS A BUTTON" : "NO TILT SENSOR - USE BUTTONS", 2,
                   G.imu_ok ? C_GREY : C_RED);
        gfx_text_c(240, 374, board_haptics_enabled() ? "HOLD BUTTON: BUZZ ON" : "HOLD BUTTON: BUZZ OFF", 2,
                   board_haptics_enabled() ? C_LBLUE : C_ORANGE);
        break;
    case ST_COUNT: {
        snprintf(buf, sizeof(buf), "%d", countdown_number(G.t));
        gfx_text_c(240, 120, buf, 20, C_WHITE);
        gfx_text_c(240, 290, "HOLD STEADY", 3, C_YELLOW);
        break;
    }
    case ST_RACE:
        if (G.t < 0.9f) {
            gfx_text_c(240, 130, "ROW!", 12, C_GREEN);
        }
        break;
    case ST_FINISH:
        if (G.t < 0.6f) {
            break;
        }
        gfx_fill_rect(40, 90, 400, 260, C_PANEL);
        gfx_fill_rect(40, 90, 400, 4, G.winner == 1 ? C_GREEN : C_RED);
        gfx_text_c(240, 112, G.winner == 1 ? "YOU WIN!" : "CPU WINS", 6, G.winner == 1 ? C_GREEN : C_RED);
        if (G.me.fin >= 0) {
            snprintf(buf, sizeof(buf), "TIME %.1f S", G.me.fin);
        } else {
            snprintf(buf, sizeof(buf), "TIME --");
        }
        gfx_text_c(240, 182, buf, 3, C_WHITE);
        if (G.me.fin >= 0 && G.cpu.fin >= 0) {
            snprintf(buf, sizeof(buf), "GAP %.1f S", fabsf(G.me.fin - G.cpu.fin));
            gfx_text_c(240, 220, buf, 2, C_LBLUE);
        }
        snprintf(buf, sizeof(buf), G.winner == 1 ? "NEXT: LEVEL %d" : "RETRY LEVEL %d",
                 G.winner == 1 ? G.level + 1 : G.level);
        gfx_text_c(240, 252, buf, 2, C_YELLOW);
        if (G.t > 3.0f && ((int)(G.t * 2.5f) & 1) == 0) {
            gfx_text_c(240, 296, "ROW TO RACE AGAIN", 2, C_GREEN);
        }
        break;
    }
}

static void render(void)
{
    draw_world();
    draw_kayak(&G.cpu, &spr_kayak_cpu, &spr_kayak_cpu_0, &spr_kayak_cpu_1);
    draw_kayak(&G.me, &spr_kayak_player, &spr_kayak_player_0, &spr_kayak_player_1);
    draw_particles();
    draw_trees();
    draw_hud();
    draw_overlay();
}

void game_run(void)
{
    gfx_init();
    memset(&G, 0, sizeof(G));
    G.level = 1;
    G.imu_ok = board_imu_ok();
    reset_race();
    G.st = ST_TITLE;

    /* Seed the neutral angle with the first reading. */
    read_tilt(1.0f);
    G.center = G.tilt;

    int64_t last = esp_timer_get_time();
    int64_t fps_t = last;
    int frames = 0;
    while (1) {
        int64_t now = esp_timer_get_time();
        float dt = (now - last) / 1e6f;
        if (dt > 0.1f) {
            dt = 0.1f;
        }
        last = now;

        update(dt);
        gfx_present(render);

        frames++;
        if (now - fps_t > 2000000) {
            G.fps = frames / 2;
            ESP_LOGI(TAG, "fps=%d state=%d tilt=%.2f rel=%.2f acc=(%.2f, %.2f, %.2f) me=%.1fm cpu=%.1fm",
                     G.fps, G.st, G.tilt, G.tilt - G.center, G.ax, G.ay, G.az, G.me.d, G.cpu.d);
            frames = 0;
            fps_t = now;
        }
        vTaskDelay(1);
    }
}
