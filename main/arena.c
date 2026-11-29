#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_random.h"
#include "board.h"
#include "audio.h"
#include "motion.h"
#include "arena.h"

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

void arena_stadium(float cam_px, bool excited, float t)
{
    gfx_fill_rect(0, 0, LCD_W, 118, C_SKY);
    if (arena_rows(0, 118)) {
        gfx_fill_circle(410, 46, 22, RGB(255, 236, 150));
    }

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

void bar_init(bar_t *b, float start, float step, float max)
{
    b->bar = start;
    b->step = step;
    b->max = max;
    b->best = -1.0f;
    b->tries = 0;
    b->out = false;
}

void bar_result(bar_t *b, bool cleared)
{
    if (cleared) {
        b->best = b->bar;
        b->tries = 0;
        b->bar += b->step;
        if (b->bar > b->max + 0.001f) {
            b->out = true;
        }
    } else if (++b->tries >= 3) {
        b->out = true;
    }
}

void bar_draw(const bar_t *b, const char *title)
{
    char buf[24];
    gfx_text(16, 12, title, 3, C_WHITE);
    snprintf(buf, sizeof(buf), "BAR %.2f M", b->bar);
    gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 12, buf, 2, C_YELLOW);
    char marks[8] = "";
    for (int i = 0; i < b->tries; i++) {
        marks[i] = 'X';
    }
    marks[b->tries] = 0;
    snprintf(buf, sizeof(buf), "TRY %d/3 %s", b->tries < 3 ? b->tries + 1 : 3, marks);
    gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 34, buf, 2, b->tries ? C_ORANGE : C_WHITE);
    if (b->best >= 0.0f) {
        snprintf(buf, sizeof(buf), "BEST %.2f", b->best);
        gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 56, buf, 2, C_GOLD);
    }
}

void attempts_add(attempts_t *a, float mark)
{
    if (a->n < ATTEMPTS) {
        a->mark[a->n++] = mark;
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
