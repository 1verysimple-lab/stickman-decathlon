#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_random.h"
#include "board.h"
#include "audio.h"
#include "motion.h"
#include "arena.h"
#include "scores.h"
#include "rewind.h"

static struct {
    float perf;
    char label[8], who[16];
} s_target = {-1.0f, "", ""};

void arena_set_target(float perf, const char *label, const char *who)
{
    s_target.perf = perf;
    snprintf(s_target.label, sizeof(s_target.label), "%s", label ? label : "");
    snprintf(s_target.who, sizeof(s_target.who), "%s", who ? who : "");
}

float arena_target(void)
{
    return s_target.perf;
}

const char *arena_target_label(void)
{
    return s_target.label;
}

void arena_target_line(float x, float y_ground)
{
    if (s_target.perf <= 0.0f || x < -40.0f || x > 520.0f) {
        return;
    }
    gfx_fill_rect((int)x - 1, ARENA_GROUND_TOP + 10, 3, (int)(y_ground - ARENA_GROUND_TOP) + 30, C_GOLD);
    gfx_fill_rect((int)x + 2, ARENA_GROUND_TOP + 10, 34, 16, C_GOLD);
    gfx_text((int)x + 5, ARENA_GROUND_TOP + 14, s_target.label, 1, C_BLACK);
    gfx_text((int)x + 5, ARENA_GROUND_TOP + 30, s_target.who, 2, C_GOLD);
}

void arena_rival_times(int ev, const float def[3], float out[3])
{
    static const float k[3] = {0.97f, 1.01f, 1.07f};
    static const float kt[3] = {1.0f, 1.02f, 1.06f};
    if (s_target.perf > 0.0f) {
        /* your own PB: the fastest rival is a touch quicker than it, to chase */
        const bool pb = !strcmp(s_target.label, "PB");
        for (int i = 0; i < 3; i++) {
            out[i] = s_target.perf * (pb ? k[i] : kt[i]);
        }
        return;
    }
    (void)ev;
    /* no target (an athlete without a record yet): the beginner field */
    for (int i = 0; i < 3; i++) {
        out[i] = def[i];
    }
}

uint32_t arena_hash(int k)
{
    uint32_t h = (uint32_t)k * 2654435761u;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    return h;
}

float arena_frand(void)
{
    return (esp_random() & 0xFFFF) / 65535.0f;
}

bool arena_rows(int y0, int y1)
{
    return y1 > gfx_clip_y0() && y0 < gfx_clip_y1();
}

static struct { float wind; bool rain, night; } s_wx;
static uint8_t s_rnat[3] = {255, 255, 255};

void arena_set_rivals(const uint8_t nat[3])
{
    for (int i = 0; i < 3; i++) {
        s_rnat[i] = nat[i];
    }
}

uint8_t arena_rival_nation(int i)
{
    return (i >= 0 && i < 3) ? s_rnat[i] : 255;
}

void arena_set_weather(float wind, bool rain, bool night)
{
    s_wx.wind = wind;
    s_wx.rain = rain;
    s_wx.night = night;
}

float arena_wind(void) { return s_wx.wind; }
bool arena_rain(void) { return s_wx.rain; }
bool arena_night(void) { return s_wx.night; }

/* the sky: day (sun), rain (grey) or night (moon, stars, floodlights), plus the wind flag */
static void sky(float cam_px, float t)
{
    const uint16_t c = s_wx.night ? RGB(12, 18, 44) : s_wx.rain ? RGB(120, 132, 150) : C_SKY;
    gfx_fill_rect(0, 0, LCD_W, 118, c);
    if (!arena_rows(0, 118)) {
        return;
    }
    if (s_wx.night) {
        for (int k = 0; k < 26; k++) {
            const uint32_t h = arena_hash(k * 977);
            gfx_fill_rect((int)(h % LCD_W), (int)((h >> 9) % 100), 2, 2, (k & 3) ? RGB(200, 210, 255) : C_WHITE);
        }
        gfx_fill_circle(410, 40, 17, RGB(235, 238, 250));
        gfx_fill_circle(418, 34, 15, c);   /* crescent */
        for (int s = 0; s < 2; s++) {
            /* floodlight towers with glowing heads */
            const float x = s ? 372.0f : 70.0f;
            gfx_fill_rect((int)x - 2, 30, 4, 88, RGB(70, 76, 96));
            gfx_fill_rect((int)x - 16, 22, 32, 12, RGB(255, 250, 220));
            gfx_fill_circle_alpha(x, 28.0f, 34.0f, RGB(255, 245, 200), 50);
        }
    } else if (!s_wx.rain) {
        gfx_fill_circle(410, 46, 22, RGB(255, 236, 150));
    }
    if (s_wx.rain) {
        for (int k = 0; k < 60; k++) {
            const uint32_t h = arena_hash(k * 131 + 7);
            const float x = (float)(h % (LCD_W + 40)) - 20.0f + s_wx.wind * 3.0f;
            const float y = fmodf((float)((h >> 8) % 220) + t * 420.0f, 220.0f);
            gfx_line(x, y, x + 3.0f + s_wx.wind, y + 12.0f, 1.2f, RGB(200, 215, 235));
        }
    }
    /* the wind flag, centre top: flutters the way the wind blows */
    if (fabsf(s_wx.wind) >= 0.05f || s_wx.rain) {
        char buf[16];
        const float w = s_wx.wind, dir = w >= 0.0f ? 1.0f : -1.0f, len = 14.0f + 6.0f * fminf(fabsf(w), 4.0f);
        const float px = 224.0f, py = 76.0f;
        gfx_fill_rect((int)px - 1, (int)py, 2, 34, C_WHITE);
        const float flap = sinf(t * (6.0f + 3.0f * fabsf(w))) * 3.0f;
        const float xs[4] = {px, px + dir * len, px + dir * len, px};
        const float ys[4] = {py, py + 4.0f + flap, py + 10.0f + flap, py + 14.0f};
        gfx_fill_quad(xs, ys, fabsf(w) > 2.0f ? C_RED : C_ORANGE);
        snprintf(buf, sizeof(buf), "%+.1f M/S", w);
        gfx_text(244, 92, buf, 2, fabsf(w) > 2.0f ? C_ORANGE : C_WHITE);
    }
    (void)cam_px;
}

void arena_stadium(float cam_px, bool excited, float t)
{
    sky(cam_px, t);

    gfx_fill_rect(0, 118, LCD_W, 88, C_STAND);
    if (arena_rows(118, 206)) {
        static const uint16_t cc[] = {
            RGB(229, 57, 53), RGB(255, 214, 60), RGB(240, 240, 240), RGB(60, 140, 255),
            RGB(255, 140, 0), RGB(70, 200, 110), RGB(200, 90, 240)
        };
        const float off = cam_px * 0.5f;
        for (int row = 0; row < 4; row++) {
            const int y = 130 + row * 20;
            const int k0 = (int)floorf(off / 10.0f) - 1;
            for (int k = k0; k < k0 + 52; k++) {
                const uint32_t h = arena_hash(k * 7 + row * 131);
                const float x = k * 10.0f - off + (row & 1) * 5.0f;
                const float bob = excited ? sinf(t * 11.0f + (float)(h & 15)) * 2.5f : 0.0f;
                gfx_fill_circle(x, y + bob, 4.0f, cc[h % 7]);
            }
        }
    }

    if (arena_rows(206, 222)) {
        const int k0 = (int)floorf(cam_px / 120.0f) - 1;
        for (int k = k0; k < k0 + 6; k++) {
            const float x = k * 120.0f - cam_px;
            gfx_fill_rect((int)x, 206, 118, 16, (k & 1) ? RGB(20, 60, 140) : RGB(200, 30, 40));
            gfx_text((int)x + 8, 210, (k & 1) ? "STICKMAN" : "DECATHLON", 1, C_WHITE);
        }
    }
}

float arena_run_speed(float v, float rate, float vtop, float dt)
{
    /* Same feel as the 100 m: ~10 strides/s gives ~3/4 of top speed. */
    const float vt = vtop * tanhf(rate / 10.0f);
    const float dv = arena_clampf((vt - v) * 2.2f, -3.5f, 7.0f);
    return fmaxf(0.0f, v + dv * dt);
}

void arena_shake_meter(int x, int y, float rate, float v)
{
    char buf[16];
    const int w = 220, h = 12;
    gfx_fill_rect(x - 2, y - 2, w + 4, h + 4, C_DARK);
    const float k = arena_clampf(rate / 20.0f, 0.0f, 1.0f);
    gfx_fill_rect(x, y, (int)(w * k), h, k > 0.7f ? C_GREEN : (k > 0.4f ? C_YELLOW : C_ORANGE));
    snprintf(buf, sizeof(buf), "%.1f M/S", v);
    gfx_text(x + w + 10, y - 1, buf, 2, C_WHITE);
}

void arena_angle_gauge(int x, int y, float deg, float lo, float hi)
{
    char buf[16];
    const int w = 220, h = 14;
    gfx_fill_rect(x - 2, y - 2, w + 4, h + 4, C_DARK);
    const int gl = x + (int)(w * lo / 90.0f), gh = x + (int)(w * hi / 90.0f);
    gfx_fill_rect(gl, y, gh - gl, h, RGB(40, 110, 60));
    const int px = x + (int)(w * arena_clampf(deg, 0.0f, 90.0f) / 90.0f);
    const bool good = deg >= lo && deg <= hi;
    gfx_fill_rect(px - 3, y - 5, 6, h + 10, good ? C_GREEN : C_WHITE);
    snprintf(buf, sizeof(buf), "%2.0f DEG", deg);
    gfx_text(x + w + 10, y, buf, 2, good ? C_GREEN : C_WHITE);
}

/* ---------- rhythm running ---------- */

void tiltrun_reset(tiltrun_t *r)
{
    memset(r, 0, sizeof(*r));
    r->center = motion_roll();
    r->steady = 0.5f;
}

float tiltrun_update(tiltrun_t *r, float v, float vtop, float dt)
{
    r->t += dt;
    r->rel = motion_roll() - r->center;
    int s = 0;
    if (r->rel < -TILTRUN_TH && r->side != -1) {
        s = -1;
    } else if (r->rel > TILTRUN_TH && r->side != 1) {
        s = 1;
    }
    if (s) {
        const float d = r->t - r->last_t;
        if (r->strides > 0 && d < 1.5f) {
            const float inst = 1.0f / fmaxf(d, 0.12f);
            r->cad += (inst - r->cad) * 0.45f;
            if (r->prev_dt > 0.0f) {
                const float var = fabsf(d - r->prev_dt) / r->prev_dt;
                const float st = 1.0f - fminf(1.0f, var * 2.5f);
                r->steady += (st - r->steady) * 0.35f;
            }
            r->prev_dt = d;
        } else {
            r->cad = fmaxf(r->cad, 1.2f);   /* first stride from standing */
            r->prev_dt = 0.0f;
        }
        r->last_t = r->t;
        r->side = s;
        r->strides++;
        static const uint16_t p[] = {14};
        board_haptic_pattern(p, 1, 0.55f);
        audio_tone(170.0f, 110.0f, 22, 0.22f);
    }
    if (r->t - r->last_t > 0.6f) {
        r->cad *= expf(-dt * 1.8f);           /* stopped tilting: slow down */
    }
    const float k = arena_clampf(r->cad / 3.2f, 0.0f, 1.0f);
    const float vt = vtop * powf(k, 0.85f) * (0.82f + 0.18f * r->steady);
    const float dv = arena_clampf((vt - v) * 2.0f, -3.0f, 6.0f);
    return fmaxf(0.0f, v + dv * dt);
}

void tiltrun_meter(const tiltrun_t *r, int x, int y)
{
    char buf[20];
    const int w = 220, h = 12, half = w / 2;
    const int tz = (int)(TILTRUN_TH / 0.6f * half);
    const int next = -r->side;   /* 0 = either */
    gfx_fill_rect(x - 2, y - 2, w + 4, h + 4, C_DARK);
    gfx_fill_rect(x, y, half - tz, h, next <= 0 ? RGB(40, 140, 255) : RGB(25, 55, 95));
    gfx_fill_rect(x + half + tz, y, half - tz, h, next >= 0 ? RGB(235, 45, 55) : RGB(90, 30, 35));
    const int px = x + half + (int)(arena_clampf(r->rel / 0.6f, -1.0f, 1.0f) * half);
    gfx_fill_rect(px - 3, y - 5, 6, h + 10, C_WHITE);
    snprintf(buf, sizeof(buf), "%.1f/S", r->cad);
    gfx_text(x + w + 10, y - 1, buf, 2, r->steady > 0.7f ? C_GREEN : C_WHITE);
}

/* ---------- ring track ---------- */

#define RB_K       2200.0f     /* px/s^2 per unit of tilt */
#define RB_DRAG    0.9f        /* water: you glide, so plan your turns */
#define RB_ROLL    (-1.0f)     /* same left/right as diving / skateboard */
#define RB_PITCH   1.0f

void ringball_reset(ringball_t *b, float ang_deg)
{
    memset(b, 0, sizeof(*b));
    const float a = ang_deg * 0.0174533f, r = 0.5f * (RING_RIN + RING_ROUT);
    b->x = RING_CX + sinf(a) * r;
    b->y = RING_CY - cosf(a) * r;
    b->prev_ang = atan2f(b->x - RING_CX, -(b->y - RING_CY));
    b->roll0 = motion_roll();
    b->pitch0 = motion_pitch();
}

void ringball_update(ringball_t *b, float dt)
{
    const float ax = RB_ROLL * RB_K * (motion_roll() - b->roll0);
    const float ay = RB_PITCH * RB_K * (motion_pitch() - b->pitch0);
    const float fr = expf(-dt * RB_DRAG);
    b->vx = (b->vx + ax * dt) * fr;
    b->vy = (b->vy + ay * dt) * fr;
    b->x += b->vx * dt;
    b->y += b->vy * dt;
    if (b->wall_flash > 0.0f) {
        b->wall_flash -= dt;
    }

    /* walls: bounce the radial part, and lose speed along the track */
    const float dx = b->x - RING_CX, dy = b->y - RING_CY;
    const float r = sqrtf(dx * dx + dy * dy);
    const float rmin = RING_RIN + RING_BALL, rmax = RING_ROUT - RING_BALL;
    if (r > 0.1f && (r < rmin || r > rmax)) {
        const float nx = dx / r, ny = dy / r;
        const float rr = r < rmin ? rmin : rmax;
        b->x = RING_CX + nx * rr;
        b->y = RING_CY + ny * rr;
        const float vn = b->vx * nx + b->vy * ny;
        const float tx = b->vx - vn * nx, ty = b->vy - vn * ny;
        if (fabsf(vn) > 25.0f) {
            b->wall_hits++;
            b->wall_flash = 0.25f;
            static const uint16_t p[] = {25};
            board_haptic_pattern(p, 1, 0.7f);
            audio_tone(240.0f, 160.0f, 50, 0.3f);
        }
        b->vx = tx * 0.5f - vn * 0.3f * nx;
        b->vy = ty * 0.5f - vn * 0.3f * ny;
    }

    /* progress around the centre (0 = top, clockwise positive) */
    const float ang = atan2f(b->x - RING_CX, -(b->y - RING_CY));
    float d = ang - b->prev_ang;
    if (d > 3.14159f) {
        d -= 6.28318f;
    } else if (d < -3.14159f) {
        d += 6.28318f;
    }
    b->deg += d * 57.2958f;
    b->prev_ang = ang;
}

float ringball_speed(const ringball_t *b)
{
    return sqrtf(b->vx * b->vx + b->vy * b->vy);
}

float ringball_ang_speed(const ringball_t *b)
{
    const float dx = b->x - RING_CX, dy = b->y - RING_CY;
    const float r2 = dx * dx + dy * dy;
    if (r2 < 1.0f) {
        return 0.0f;
    }
    /* clockwise on screen (y down): cross(r, v) / r^2 */
    return (dx * b->vy - dy * b->vx) / r2 * 57.2958f;
}

void ringball_draw_track(uint16_t water, uint16_t deck)
{
    gfx_fill_circle(RING_CX, RING_CY, RING_ROUT + 10.0f, deck);
    gfx_fill_circle(RING_CX, RING_CY, RING_ROUT, water);
    gfx_fill_circle(RING_CX, RING_CY, RING_RIN, deck);
    /* lane ropes */
    const float rm = 0.5f * (RING_RIN + RING_ROUT);
    gfx_ring_alpha(RING_CX, RING_CY, rm - 25.0f, 2.0f, C_WHITE, 70);
    gfx_ring_alpha(RING_CX, RING_CY, rm + 25.0f, 2.0f, C_WHITE, 70);
    /* start / finish line at the top */
    gfx_fill_rect((int)RING_CX - 2, (int)(RING_CY - RING_ROUT), 4, (int)(RING_ROUT - RING_RIN), C_WHITE);
}

void ringball_draw_ball(const ringball_t *b, uint16_t col)
{
    if (b->wall_flash > 0.0f) {
        gfx_ring_alpha(b->x, b->y, RING_BALL + 8.0f, 3.0f, C_WHITE, 180);
    }
    gfx_fill_circle(b->x, b->y, RING_BALL + 2.0f, C_BLACK);
    gfx_fill_circle(b->x, b->y, RING_BALL, col);
}

void arena_rumble(float *timer, float speed01, float dt)
{
    *timer -= dt;
    if (speed01 < 0.05f) {
        return;
    }
    if (*timer <= 0.0f) {
        const float pitch = 0.7f + 0.6f * arena_clampf(speed01, 0.0f, 1.0f);
        audio_play_pitch(SND_RUMBLE, 0.15f + 0.3f * speed01, pitch);
        *timer = 0.9f / pitch;   /* overlaps the clip's fade-out */
    }
}

/* ---------- action cues ---------- */

#define NQ 8
static struct {
    float delay, f0, f1, gain;
    int ms;
    bool used;
} s_q[NQ];

static void tone_at(float delay, float f0, float f1, int ms, float gain)
{
    if (delay <= 0.0f) {
        audio_tone(f0, f1, ms, gain);
        return;
    }
    for (int i = 0; i < NQ; i++) {
        if (!s_q[i].used) {
            s_q[i].used = true;
            s_q[i].delay = delay;
            s_q[i].f0 = f0;
            s_q[i].f1 = f1;
            s_q[i].ms = ms;
            s_q[i].gain = gain;
            return;
        }
    }
}

void cue_tick(float dt)
{
    for (int i = 0; i < NQ; i++) {
        if (s_q[i].used) {
            s_q[i].delay -= dt;
            if (s_q[i].delay <= 0.0f) {
                s_q[i].used = false;
                audio_tone(s_q[i].f0, s_q[i].f1, s_q[i].ms, s_q[i].gain);
            }
        }
    }
}

void cue(cue_t c)
{
    switch (c) {
    case CUE_FLICK: {
        static const uint16_t p[] = {60, 50, 60};
        tone_at(0.0f, 400.0f, 1400.0f, 130, 0.75f);
        board_haptic_pattern(p, 3, 1.0f);
        break;
    }
    case CUE_THROW: {
        static const uint16_t p[] = {280};
        tone_at(0.0f, 200.0f, 900.0f, 220, 0.75f);
        tone_at(0.22f, 900.0f, 1300.0f, 80, 0.6f);
        board_haptic_pattern(p, 1, 1.0f);
        break;
    }
    case CUE_TAP: {
        static const uint16_t p[] = {50, 60, 180};
        tone_at(0.0f, 1500.0f, 1500.0f, 50, 0.7f);
        tone_at(0.09f, 1500.0f, 1500.0f, 50, 0.7f);
        board_haptic_pattern(p, 3, 1.0f);
        break;
    }
    case CUE_TWIST: {
        static const uint16_t p[] = {35, 35, 35, 35, 35};
        tone_at(0.0f, 700.0f, 500.0f, 60, 0.6f);
        tone_at(0.06f, 500.0f, 800.0f, 60, 0.6f);
        tone_at(0.12f, 800.0f, 600.0f, 60, 0.6f);
        board_haptic_pattern(p, 5, 1.0f);
        break;
    }
    case CUE_AIM_OK: {
        static const uint16_t p[] = {20};
        tone_at(0.0f, 1800.0f, 1950.0f, 35, 0.35f);
        board_haptic_pattern(p, 1, 0.6f);
        break;
    }
    case CUE_RELEASE: {
        static const uint16_t p[] = {45};
        tone_at(0.0f, 1320.0f, 1320.0f, 90, 0.6f);
        board_haptic_pattern(p, 1, 0.9f);
        break;
    }
    case CUE_HEARTBEAT: {
        static const uint16_t p[] = {70, 90, 70};
        tone_at(0.0f, 90.0f, 60.0f, 60, 0.35f);
        tone_at(0.16f, 90.0f, 60.0f, 60, 0.3f);
        board_haptic_pattern(p, 3, 0.9f);
        break;
    }
    }
}

void cue_approach(cue_approach_t *a, float remaining, float range, float dt)
{
    if (remaining <= 0.0f || remaining > range) {
        a->acc = 0.0f;
        return;
    }
    const float k = remaining / range;            /* 1 far .. 0 here */
    const float interval = 0.07f + 0.40f * k;
    a->acc += dt;
    if (a->acc >= interval) {
        a->acc = 0.0f;
        audio_tone(700.0f + 900.0f * (1.0f - k), 700.0f + 900.0f * (1.0f - k), 28, 0.35f);
        static const uint16_t p[] = {16};
        board_haptic_pattern(p, 1, 0.5f);
    }
}

void attempts_add(attempts_t *a, float mark)
{
    if (a->n < ATTEMPTS) {
        const float prev = attempts_best(a);
        a->mark[a->n++] = mark;
        rewind_attempt_done(mark >= 0.0f && mark > prev);   /* keep the best one for the replay */
    }
}

float attempts_best(const attempts_t *a)
{
    float best = -1.0f;
    for (int i = 0; i < a->n; i++) {
        if (a->mark[i] > best) {
            best = a->mark[i];
        }
    }
    return best;
}

void attempts_draw(const attempts_t *a)
{
    char buf[24];
    const int cur = a->n < ATTEMPTS ? a->n + 1 : ATTEMPTS;
    snprintf(buf, sizeof(buf), "ATTEMPT %d/%d", cur, ATTEMPTS);
    gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 12, buf, 2, C_WHITE);
    for (int i = 0; i < a->n; i++) {
        if (a->mark[i] < 0.0f) {
            snprintf(buf, sizeof(buf), "%d: FOUL", i + 1);
        } else {
            snprintf(buf, sizeof(buf), "%d: %.2f", i + 1, a->mark[i]);
        }
        const bool best = a->mark[i] >= 0.0f && a->mark[i] == attempts_best(a);
        gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 34 + i * 20, buf, 2,
                 a->mark[i] < 0.0f ? C_RED : (best ? C_GOLD : C_WHITE));
    }
}
