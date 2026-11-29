#include <math.h>
#include <stdio.h>
#include "esp_random.h"
#include "board.h"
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
