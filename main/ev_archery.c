/*
 * Event 9: ARCHERY — steady the scope with tilt, tap to shoot.
 *
 * The scope sways like a real hand (slow drift + breathing) and the sway grows
 * the longer you hold. Tilt left/right and forward/back to steer it; tap the
 * screen to loose the arrow. Each arrow has its own wind, which pushes the
 * arrow sideways, so aim off-centre into the wind. 6 arrows, 10 points max each.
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

static const char *TAG = "archery";

#define ARROWS      6
#define TGT_X       240.0f
#define TGT_Y       205.0f
#define RING_W      15.0f      /* 10 rings x 15 px = 150 px radius */
#define STEER_K     420.0f     /* px of scope movement per unit of tilt (sine) */
#define PITCH_SIGN  1.0f       /* flip if forward/back feels upside down */
#define TIME_LIMIT  12.0f
#define FLIGHT_T    0.35f
#define WIND_PX     38.0f      /* drift at full wind */

typedef enum { PH_READY, PH_AIM, PH_FLIGHT, PH_HIT, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t;
    int n;                       /* arrows shot */
    int score[ARROWS];
    float hx[ARROWS], hy[ARROWS];
    float roll0, pitch0;
    float sx, sy;                /* scope position (px) */
    float ph1, ph2, ph3;         /* sway phase offsets */
    float wind;                  /* -1..1 for this arrow */
    float dx, dy, vx, vy;        /* wandering hand drift (px, px/s) */
    float jolt_t;                /* time to the next twitch */
    float shot_x, shot_y;        /* where the arrow will land */
    bool gold_in;
    const char *msg;
    uint16_t msg_col;
} A;

static int total(void)
{
    int s = 0;
    for (int i = 0; i < A.n; i++) {
        s += A.score[i];
    }
    return s;
}

static void next_arrow(void)
{
    A.ph = PH_READY;
    A.t = 0.0f;
    A.ph1 = arena_frand() * 6.28f;
    A.ph2 = arena_frand() * 6.28f;
    A.ph3 = arena_frand() * 6.28f;
    A.wind = (arena_frand() * 2.0f - 1.0f) * (0.3f + 0.7f * arena_frand());
    A.sx = TGT_X;
    A.sy = TGT_Y + 120.0f;      /* raise the bow from below */
    A.gold_in = false;
    A.dx = A.dy = A.vx = A.vy = 0.0f;
    A.jolt_t = 1.2f + arena_frand() * 1.6f;
    A.msg = "HOLD STEADY";
    A.msg_col = C_WHITE;
}

static void start(void)
{
    memset(&A, 0, sizeof(A));
    next_arrow();
}

static int ring_for(float x, float y)
{
    const float d = sqrtf((x - TGT_X) * (x - TGT_X) + (y - TGT_Y) * (y - TGT_Y));
    const int r = 10 - (int)floorf(d / RING_W);
    return r < 0 ? 0 : r;
}

static void shoot(void)
{
    /* wind drift + a little release wobble */
    A.shot_x = A.sx + A.wind * WIND_PX + (arena_frand() - 0.5f) * 6.0f;
    A.shot_y = A.sy + (arena_frand() - 0.5f) * 6.0f;
    A.ph = PH_FLIGHT;
    A.t = 0.0f;
    A.msg = NULL;
    audio_tone(900.0f, 300.0f, 80, 0.4f);   /* twang */
    audio_play_pitch(SND_WHOOSH, 0.45f, 1.7f);
    static const uint16_t p[] = {40};
    board_haptic_pattern(p, 1, 1.0f);
}

static bool update(float dt, const ev_input_t *in)
{
    A.t += dt;

    switch (A.ph) {
    case PH_READY:
        if (A.t > 0.9f && A.t - dt <= 0.9f) {
            A.roll0 = motion_roll();
            A.pitch0 = motion_pitch();
        }
        /* bow comes up into the aim */
        A.sy += (TGT_Y - A.sy) * fminf(1.0f, dt * 4.0f);
        if (A.t > 1.2f) {
            A.ph = PH_AIM;
            A.t = 0.0f;
            A.msg = "TILT TO AIM - TAP TO SHOOT";
            A.msg_col = C_YELLOW;
            audio_tone(880.0f, 880.0f, 60, 0.3f);
        }
        break;

    case PH_AIM: {
        /* Hand sway, three layers you have to fight:
         *  1. rhythmic sway + tremor + breathing, growing after 3 s
         *  2. a wandering drift (random-forced spring) that pulls you off aim
         *  3. sudden twitches every 1-3 s, with a tiny buzz so you can react */
        const float tt = A.t;
        const float amp = 26.0f * (1.0f + fmaxf(0.0f, tt - 3.0f) * 0.4f);
        const float swx = amp * (0.6f * sinf(1.3f * tt + A.ph1) + 0.3f * sinf(2.9f * tt + A.ph2)
                                 + 0.15f * sinf(7.1f * tt + A.ph3));
        const float swy = amp * (0.5f * sinf(1.1f * tt + A.ph2) + 0.25f * sinf(3.3f * tt + A.ph3))
                          + 12.0f * sinf(tt * 1.6f);   /* breathing */

        const float force = 1800.0f * (1.0f + fmaxf(0.0f, tt - 3.0f) * 0.25f);
        A.vx += (-4.0f * A.dx - 2.5f * A.vx + (arena_frand() - 0.5f) * force) * dt;
        A.vy += (-4.0f * A.dy - 2.5f * A.vy + (arena_frand() - 0.5f) * force) * dt;
        A.jolt_t -= dt;
        if (A.jolt_t <= 0.0f) {
            A.jolt_t = 1.0f + arena_frand() * 2.0f;
            const float a = arena_frand() * 6.2832f;
            A.vx += cosf(a) * 230.0f;
            A.vy += sinf(a) * 230.0f;
            static const uint16_t p[] = {18};
            board_haptic_pattern(p, 1, 0.5f);
        }
        A.dx = arena_clampf(A.dx + A.vx * dt, -95.0f, 95.0f);
        A.dy = arena_clampf(A.dy + A.vy * dt, -95.0f, 95.0f);

        const float tx = TGT_X + swx + A.dx + STEER_K * (motion_roll() - A.roll0);
        const float ty = TGT_Y + swy + A.dy + PITCH_SIGN * STEER_K * (motion_pitch() - A.pitch0);
        const float k = fminf(1.0f, dt / 0.08f);
        A.sx += (tx - A.sx) * k;
        A.sy += (ty - A.sy) * k;
        A.sx = arena_clampf(A.sx, 10.0f, LCD_W - 10.0f);
        A.sy = arena_clampf(A.sy, 30.0f, LCD_H - 30.0f);

        /* tick when the scope (after wind) sits in the gold */
        const bool gold = ring_for(A.sx + A.wind * WIND_PX, A.sy) >= 9;
        if (gold && !A.gold_in) {
            cue(CUE_AIM_OK);
        }
        A.gold_in = gold;

        if (A.t > 0.25f && (in->tap || in->btn_ai)) {
            shoot();
        } else if (A.t > TIME_LIMIT) {
            shoot();   /* arms give out: the arrow goes wherever you are */
        }
        break;
    }

    case PH_FLIGHT:
        if (A.t >= FLIGHT_T) {
            const int s = ring_for(A.shot_x, A.shot_y);
            A.score[A.n] = s;
            A.hx[A.n] = A.shot_x;
            A.hy[A.n] = A.shot_y;
            A.n++;
            A.ph = PH_HIT;
            A.t = 0.0f;
            static char buf[16];
            if (s == 10) {
                snprintf(buf, sizeof(buf), "BULLSEYE!");
                A.msg_col = C_GOLD;
                audio_play_pitch(SND_THOCK, 0.8f, 1.25f);
                audio_tone(1046.5f, 2093.0f, 200, 0.4f);
                audio_play(SND_CHEER, 0.4f);
                board_vibrate(150);
            } else if (s == 0) {
                snprintf(buf, sizeof(buf), "MISS");
                A.msg_col = C_RED;
                audio_play(SND_OOH, 0.4f);
            } else {
                snprintf(buf, sizeof(buf), "%d", s);
                A.msg_col = s >= 7 ? C_GREEN : C_WHITE;
                audio_play_pitch(SND_THOCK, 0.7f, 0.9f + 0.03f * s);
                board_vibrate(60);
            }
            A.msg = buf;
            ESP_LOGI(TAG, "arrow %d: wind %.2f -> %d", A.n, A.wind, s);
        }
        break;

    case PH_HIT:
        if (A.t > 1.3f || (A.t > 0.5f && in->tap)) {
            if (A.n >= ARROWS) {
                A.ph = PH_DONE;
                A.t = 0.0f;
                static char buf[24];
                snprintf(buf, sizeof(buf), "%d / %d", total(), ARROWS * 10);
                A.msg = buf;
                A.msg_col = C_GOLD;
                audio_set_water_level(0.3f);
            } else {
                next_arrow();
            }
        }
        break;

    case PH_DONE:
        if (A.t > 2.5f || (A.t > 0.8f && (in->tap || in->btn_ai))) {
            audio_set_water_level(0.0f);
            return true;
        }
        break;
    }
    return false;
}

/* ---------- render ---------- */

static void draw_target(void)
{
    const uint16_t red = RGB(220, 35, 40), white = RGB(245, 245, 245);
    /* stand */
    gfx_line(TGT_X - 80, TGT_Y + 120, TGT_X - 110, TGT_Y + 220, 8.0f, RGB(120, 80, 45));
    gfx_line(TGT_X + 80, TGT_Y + 120, TGT_X + 110, TGT_Y + 220, 8.0f, RGB(120, 80, 45));
    gfx_fill_circle(TGT_X, TGT_Y, 10 * RING_W + 6, RGB(150, 120, 80));   /* straw boss */
    /* red / white rings, red bullseye (ring 10) */
    for (int r = 1; r <= 10; r++) {
        gfx_fill_circle(TGT_X, TGT_Y, (11 - r) * RING_W, (r & 1) ? white : red);
    }
    for (int r = 1; r <= 10; r++) {
        gfx_ring_alpha(TGT_X, TGT_Y, r * RING_W, 1.0f, RGB(60, 20, 20), 110);
    }
    gfx_fill_circle(TGT_X, TGT_Y, 2.0f, white);
}

static void draw_arrow_hit(float x, float y)
{
    gfx_line(x, y, x + 8, y + 10, 3.0f, RGB(60, 40, 20));       /* shaft stub */
    gfx_line(x + 8, y + 10, x + 13, y + 16, 5.0f, RGB(230, 60, 60));   /* fletching */
    gfx_fill_circle(x, y, 2.5f, C_BLACK);
}

static void draw_archer(void)
{
    const float x = 70.0f, y = 470.0f, s = 0.7f;
    stick_pose_t p;
    stick_pose_stand(&p);
    /* how far the string is drawn: pulled back while the bow comes up */
    float draw = 1.0f;
    if (A.ph == PH_READY) {
        draw = arena_clampf((A.t - 0.3f) / 0.8f, 0.0f, 1.0f);
    } else if (A.ph == PH_FLIGHT || A.ph == PH_HIT) {
        draw = 0.0f;
    }
    const float rel_t = (A.ph == PH_FLIGHT) ? A.t : (A.ph == PH_HIT ? 1.0f : 9.0f);
    const float recoil = (A.ph == PH_FLIGHT || A.ph == PH_HIT) ? expf(-rel_t * 7.0f) : 0.0f;
    p.sh[0] = 1.75f + 0.18f * recoil;        /* bow arm out, kicks up on release */
    p.elb[0] = 0.08f;
    p.sh[1] = 1.55f + 0.1f * draw;           /* drawing hand comes back to the chin */
    p.elb[1] = 0.6f + 1.6f * draw;
    p.lean = -0.05f - 0.12f * recoil;        /* shoulders rock back */
    p.head = 0.1f;
    if (A.ph == PH_FLIGHT || A.ph == PH_HIT) {
        p.sh[1] = 1.85f - 0.3f * recoil;     /* release hand flies back past the ear */
        p.elb[1] = 2.6f;
    }
    if (A.ph == PH_DONE) {
        stick_pose_celebrate(&p, A.t);
    }
    stick_style(stick_player_band(), NULL);
    stick_draw(x, y, s, &p, stick_player_body(), C_WHITE);
    if (A.ph == PH_DONE) {
        return;
    }
    float bx, by, hx, hy;
    stick_hand(x, y, s, &p, 0, &bx, &by);
    stick_hand(x, y, s, &p, 1, &hx, &hy);
    /* bow: the stave flexes into a deeper curve the further it's drawn; the
     * limb tips pull in towards the archer */
    const float bend = 5.0f + 9.0f * draw;
    const float half = 31.0f - 4.0f * draw;
    float px = 0.0f, py = 0.0f;
    float tips[2][2] = {{0}};
    for (int i = 0; i <= 8; i++) {
        const float v = -1.0f + 2.0f * i / 8.0f;               /* -1 top .. 1 bottom */
        const float qx = bx + 6.0f - bend * v * v, qy = by + v * half;
        if (i > 0) {
            gfx_line(px, py, qx, qy, i == 4 || i == 5 ? 4.0f : 3.0f, RGB(140, 90, 40));
        }
        px = qx;
        py = qy;
        if (i == 0) {
            tips[0][0] = qx, tips[0][1] = qy;
        } else if (i == 8) {
            tips[1][0] = qx, tips[1][1] = qy;
        }
    }
    gfx_fill_rect((int)bx + 2, (int)by - 4, 7, 8, RGB(80, 50, 25));   /* grip */
    if (draw > 0.02f) {
        /* string in a V to the drawing hand, arrow nocked */
        const float nx = tips[0][0] + (hx - tips[0][0]) * draw, ny = by + (hy - by) * draw;
        gfx_line(tips[0][0], tips[0][1], nx, ny, 1.2f, C_WHITE);
        gfx_line(tips[1][0], tips[1][1], nx, ny, 1.2f, C_WHITE);
        gfx_line(nx, ny, bx + 16, by - 1, 2.0f, RGB(60, 40, 20));
        gfx_line(nx, ny, nx - 6, ny - 3, 2.0f, RGB(230, 60, 60));     /* fletching */
    } else {
        /* released: the string twangs back and forth, dying away */
        const float wob = sinf(rel_t * 95.0f) * 7.0f * recoil;
        const float mx = tips[0][0] + wob, my = by;
        gfx_line(tips[0][0], tips[0][1], mx, my, 1.2f, C_WHITE);
        gfx_line(tips[1][0], tips[1][1], mx, my, 1.2f, C_WHITE);
        if (A.ph == PH_FLIGHT && A.t < 0.12f) {
            /* smear streaks where the arrow just left */
            for (int k = 1; k <= 3; k++) {
                gfx_fill_rect_alpha((int)bx + 10 + k * 14, (int)by - 2 - k * 3, 16, 2, C_WHITE, (uint8_t)(170 - k * 45));
            }
        }
    }
}

static void draw_scope(float x, float y)
{
    /* black crosshair with a white halo: readable on both red and white rings */
    gfx_ring_alpha(x, y, 22.0f, 4.5f, C_WHITE, 200);
    gfx_ring_alpha(x, y, 22.0f, 2.0f, C_BLACK, 255);
    gfx_fill_rect((int)x - 31, (int)y - 2, 22, 4, C_WHITE);
    gfx_fill_rect((int)x + 9, (int)y - 2, 22, 4, C_WHITE);
    gfx_fill_rect((int)x - 2, (int)y - 31, 4, 22, C_WHITE);
    gfx_fill_rect((int)x - 2, (int)y + 9, 4, 22, C_WHITE);
    gfx_fill_rect((int)x - 30, (int)y - 1, 20, 2, C_BLACK);
    gfx_fill_rect((int)x + 10, (int)y - 1, 20, 2, C_BLACK);
    gfx_fill_rect((int)x - 1, (int)y - 30, 2, 20, C_BLACK);
    gfx_fill_rect((int)x - 1, (int)y + 10, 2, 20, C_BLACK);
    gfx_fill_circle(x, y, 3.0f, C_WHITE);
    gfx_fill_circle(x, y, 2.0f, C_BLACK);
}

static void render(void)
{
    char buf[32];
    /* archery range: sky, tree line, lawn */
    gfx_fill_rect(0, 0, LCD_W, 150, C_SKY);
    gfx_fill_rect(0, 150, LCD_W, LCD_H - 150, C_GRASS);
    if (arena_rows(110, 160)) {
        for (int k = 0; k < 12; k++) {
            gfx_fill_circle(k * 44.0f + 10.0f, 142.0f, 24.0f + (arena_hash(k) % 10), RGB(36, 100, 44));
        }
    }
    draw_target();
    for (int i = 0; i < A.n; i++) {
        draw_arrow_hit(A.hx[i], A.hy[i]);
    }
    draw_archer();

    if (A.ph == PH_FLIGHT) {
        /* arrow shrinking into the distance towards the landing point */
        const float u = arena_clampf(A.t / FLIGHT_T, 0.0f, 1.0f);
        const float ax = 110.0f + (A.shot_x - 110.0f) * u;
        const float ay = 420.0f + (A.shot_y - 420.0f) * u - 60.0f * u * (1.0f - u);
        const float len = 34.0f * (1.0f - 0.8f * u);
        gfx_line(ax - len * 0.7f, ay + len * 0.7f, ax, ay, 3.0f, RGB(60, 40, 20));
    } else if (A.ph == PH_AIM || A.ph == PH_READY) {
        draw_scope(A.sx, A.sy);
    }

    if (arena_rows(0, 110)) {
        gfx_text(16, 12, "ARCHERY", 3, C_WHITE);
        snprintf(buf, sizeof(buf), "ARROW %d/%d", A.n < ARROWS ? A.n + 1 : ARROWS, ARROWS);
        gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 12, buf, 2, C_WHITE);
        snprintf(buf, sizeof(buf), "TOTAL %d", total());
        gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 34, buf, 2, C_GOLD);
        /* per-arrow scores */
        for (int i = 0; i < A.n; i++) {
            snprintf(buf, sizeof(buf), "%d", A.score[i]);
            gfx_text(16 + i * 30, 46, buf, 2, A.score[i] >= 9 ? C_GOLD : C_WHITE);
        }
        if (A.ph == PH_AIM || A.ph == PH_READY) {
            /* wind arrow */
            const float w = A.wind;
            gfx_text(16, 74, "WIND", 2, C_WHITE);
            const float wx0 = 120.0f, wlen = 60.0f * fabsf(w) + 6.0f;
            const float dir = w >= 0.0f ? 1.0f : -1.0f;
            gfx_line(wx0 - dir * wlen * 0.5f, 81, wx0 + dir * wlen * 0.5f, 81, 4.0f, C_CYAN);
            gfx_line(wx0 + dir * wlen * 0.5f, 81, wx0 + dir * (wlen * 0.5f - 8), 75, 3.0f, C_CYAN);
            gfx_line(wx0 + dir * wlen * 0.5f, 81, wx0 + dir * (wlen * 0.5f - 8), 87, 3.0f, C_CYAN);
            if (A.ph == PH_AIM) {
                snprintf(buf, sizeof(buf), "%.0f S", fmaxf(0.0f, TIME_LIMIT - A.t));
                gfx_text(200, 74, buf, 2, A.t > TIME_LIMIT - 3.0f ? C_RED : C_WHITE);
            }
        }
    }
    if (A.msg) {
        const bool small = A.ph == PH_AIM || A.ph == PH_READY;
        gfx_text_c(240, small ? 380 : 360, A.msg, small ? 2 : 5, A.msg_col);
    }
}

static float result(void)
{
    return (float)total();
}

const event_def_t ev_archery = {
    .key = "archery", .rules = 1,
    .state = &A, .state_size = sizeof(A), .replay_secs = 5.0f,
    .name = "ARCHERY",
    .how = {"TILT L/R + FWD/BACK", "TO STEADY THE SCOPE", "AIM INTO THE WIND", "TAP TO SHOOT - 6 ARROWS"},
    .lower_better = false,
    .unit = "PTS",
    .pts_zero = 12.0f,
    .pts_ref = 54.0f,
    .start = start,
    .update = update,
    .render = render,
    .result = result,
};
