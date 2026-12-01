/*
 * Fast strip renderer. The 480x480 frame is drawn in 48-row strips into two
 * internal DMA buffers: the CPU paints one while the other is on the wire.
 * Rotated sprites use 16.16 fixed-point stepping (zero floats in inner loop).
 */

#include <math.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "board.h"
#include "gfx.h"
#include "capture.h"

#define STRIP_H 48

static uint16_t *s_buf[2];
static int s_idx;
static uint16_t *s_cur;
static int s_y0, s_y1;

void gfx_init(void)
{
    for (int i = 0; i < 2; i++) {
        s_buf[i] = heap_caps_malloc(LCD_W * STRIP_H * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        assert(s_buf[i]);
    }
}

void gfx_present(void (*render)(void))
{
    uint16_t *shot = capture_frame_begin();   /* the PC wants a screenshot of this frame */
    for (int y0 = 0; y0 < LCD_H; y0 += STRIP_H) {
        s_cur = s_buf[s_idx];
        s_y0 = y0;
        s_y1 = y0 + STRIP_H;
        render();
        if (shot) {
            memcpy(shot + y0 * LCD_W, s_cur, LCD_W * STRIP_H * 2);
        }
        board_lcd_draw(s_y0, s_y1, s_cur);
        s_idx ^= 1;
    }
    if (shot) {
        capture_frame_done();
    }
}

int gfx_clip_y0(void)
{
    return s_y0;
}

int gfx_clip_y1(void)
{
    return s_y1;
}

/* Blend byte-swapped RGB565 `src` over `dst` with alpha a (0..255). */
static inline uint16_t blend565(uint16_t dst, uint16_t src, uint32_t a)
{
    uint32_t d = (uint16_t)((dst >> 8) | (dst << 8));
    uint32_t s = (uint16_t)((src >> 8) | (src << 8));
    uint32_t ia = 256 - a;
    uint32_t r = (((s >> 11) & 31) * a + ((d >> 11) & 31) * ia) >> 8;
    uint32_t g = (((s >> 5) & 63) * a + ((d >> 5) & 63) * ia) >> 8;
    uint32_t b = ((s & 31) * a + (d & 31) * ia) >> 8;
    uint16_t v = (uint16_t)((r << 11) | (g << 5) | b);
    return (uint16_t)((v >> 8) | (v << 8));
}

static inline void hline(int x0, int x1, int y, uint16_t c)
{
    if (y < s_y0 || y >= s_y1) {
        return;
    }
    if (x0 < 0) {
        x0 = 0;
    }
    if (x1 > LCD_W - 1) {
        x1 = LCD_W - 1;
    }
    if (x0 > x1) {
        return;
    }
    uint16_t *p = s_cur + (y - s_y0) * LCD_W + x0;
    for (int n = x1 - x0 + 1; n > 0; n--) {
        *p++ = c;
    }
}

static inline void hline_alpha(int x0, int x1, int y, uint16_t c, uint8_t alpha)
{
    if (alpha == 0 || y < s_y0 || y >= s_y1) {
        return;
    }
    if (alpha == 255) {
        hline(x0, x1, y, c);
        return;
    }
    if (x0 < 0) {
        x0 = 0;
    }
    if (x1 > LCD_W - 1) {
        x1 = LCD_W - 1;
    }
    if (x0 > x1) {
        return;
    }
    uint16_t *p = s_cur + (y - s_y0) * LCD_W + x0;
    for (int n = x1 - x0 + 1; n > 0; n--, p++) {
        *p = blend565(*p, c, alpha);
    }
}

void gfx_fill_rect(int x, int y, int w, int h, uint16_t c)
{
    int ya = y < s_y0 ? s_y0 : y;
    int yb = (y + h) > s_y1 ? s_y1 : (y + h);
    for (int yy = ya; yy < yb; yy++) {
        hline(x, x + w - 1, yy, c);
    }
}

void gfx_fill_rect_alpha(int x, int y, int w, int h, uint16_t c, uint8_t alpha)
{
    if (alpha == 0) {
        return;
    }
    int ya = y < s_y0 ? s_y0 : y;
    int yb = (y + h) > s_y1 ? s_y1 : (y + h);
    for (int yy = ya; yy < yb; yy++) {
        hline_alpha(x, x + w - 1, yy, c, alpha);
    }
}

void gfx_fill_ellipse(float cx, float cy, float rx, float ry, uint16_t c)
{
    if (rx <= 0 || ry <= 0) {
        return;
    }
    int ya = (int)floorf(cy - ry);
    int yb = (int)ceilf(cy + ry);
    if (ya < s_y0) {
        ya = s_y0;
    }
    if (yb > s_y1) {
        yb = s_y1;
    }
    for (int y = ya; y < yb; y++) {
        float dy = (y + 0.5f - cy) / ry;
        float k = 1.0f - dy * dy;
        if (k <= 0) {
            continue;
        }
        float hw = rx * sqrtf(k);
        hline((int)lroundf(cx - hw), (int)lroundf(cx + hw) - 1, y, c);
    }
}

void gfx_fill_circle(float cx, float cy, float r, uint16_t c)
{
    gfx_fill_ellipse(cx, cy, r, r, c);
}

void gfx_fill_circle_alpha(float cx, float cy, float r, uint16_t c, uint8_t alpha)
{
    if (r <= 0 || alpha == 0) {
        return;
    }
    int ya = (int)floorf(cy - r);
    int yb = (int)ceilf(cy + r);
    if (ya < s_y0) ya = s_y0;
    if (yb > s_y1) yb = s_y1;
    const float r2 = r * r;
    for (int y = ya; y < yb; y++) {
        float dy = y + 0.5f - cy;
        float k = r2 - dy * dy;
        if (k <= 0) continue;
        float hw = sqrtf(k);
        hline_alpha((int)lroundf(cx - hw), (int)lroundf(cx + hw) - 1, y, c, alpha);
    }
}

void gfx_ring_alpha(float cx, float cy, float r, float thickness, uint16_t c, uint8_t alpha)
{
    if (r <= 0.5f || thickness <= 0.2f || alpha == 0) {
        return;
    }
    float ro = r + thickness * 0.5f;
    float ri = r - thickness * 0.5f;
    if (ri < 0.0f) ri = 0.0f;
    int ya = (int)floorf(cy - ro);
    int yb = (int)ceilf(cy + ro);
    if (ya < s_y0) ya = s_y0;
    if (yb > s_y1) yb = s_y1;
    const float ro2 = ro * ro, ri2 = ri * ri;
    for (int y = ya; y < yb; y++) {
        float dy = y + 0.5f - cy;
        float dy2 = dy * dy;
        float ko = ro2 - dy2;
        if (ko <= 0.0f) continue;
        float hwo = sqrtf(ko);
        float ki = ri2 - dy2;
        if (ki <= 0.0f) {
            hline_alpha((int)lroundf(cx - hwo), (int)lroundf(cx + hwo) - 1, y, c, alpha);
        } else {
            float hwi = sqrtf(ki);
            hline_alpha((int)lroundf(cx - hwo), (int)lroundf(cx - hwi), y, c, alpha);
            hline_alpha((int)lroundf(cx + hwi), (int)lroundf(cx + hwo) - 1, y, c, alpha);
        }
    }
}

void gfx_fill_quad(const float xs[4], const float ys[4], uint16_t c)
{
    float ymin = ys[0], ymax = ys[0];
    for (int i = 1; i < 4; i++) {
        ymin = fminf(ymin, ys[i]);
        ymax = fmaxf(ymax, ys[i]);
    }
    int ya = (int)floorf(ymin);
    int yb = (int)ceilf(ymax);
    if (ya < s_y0) {
        ya = s_y0;
    }
    if (yb > s_y1) {
        yb = s_y1;
    }
    for (int y = ya; y < yb; y++) {
        float fy = y + 0.5f;
        float xl = 1e9f, xr = -1e9f;
        for (int i = 0; i < 4; i++) {
            int j = (i + 1) & 3;
            if ((ys[i] <= fy && ys[j] > fy) || (ys[j] <= fy && ys[i] > fy)) {
                float x = xs[i] + (fy - ys[i]) * (xs[j] - xs[i]) / (ys[j] - ys[i]);
                xl = fminf(xl, x);
                xr = fmaxf(xr, x);
            }
        }
        if (xl <= xr) {
            hline((int)lroundf(xl), (int)lroundf(xr), y, c);
        }
    }
}

void gfx_line(float x0, float y0, float x1, float y1, float w, uint16_t c)
{
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.01f) {
        gfx_fill_circle(x0, y0, w * 0.5f, c);
        return;
    }
    float nx = -dy / len * w * 0.5f, ny = dx / len * w * 0.5f;
    const float xs[4] = {x0 + nx, x1 + nx, x1 - nx, x0 - nx};
    const float ys[4] = {y0 + ny, y1 + ny, y1 - ny, y0 - ny};
    gfx_fill_quad(xs, ys, c);
}

/* ---------- sprites ---------- */

void gfx_sprite_alpha(const sprite_t *s, float cx, float cy, uint8_t alpha)
{
    if (alpha == 0) {
        return;
    }
    const int x0 = (int)lroundf(cx - s->w * 0.5f);
    const int y0 = (int)lroundf(cy - s->h * 0.5f);
    int ya = y0 < s_y0 ? s_y0 : y0;
    int yb = (y0 + s->h) > s_y1 ? s_y1 : (y0 + s->h);
    int xa = x0 < 0 ? 0 : x0;
    int xb = (x0 + s->w) > LCD_W ? LCD_W : (x0 + s->w);
    if (ya >= yb || xa >= xb) {
        return;
    }
    const int sw = s->w;
    if (alpha == 255) {
        for (int y = ya; y < yb; y++) {
            const int row = (y - y0) * sw + (xa - x0);
            const uint16_t *spx = s->px + row;
            const uint8_t *sa = s->a + row;
            uint16_t *dst = s_cur + (y - s_y0) * LCD_W + xa;
            for (int n = xb - xa; n > 0; n--, spx++, sa++, dst++) {
                uint8_t a = *sa;
                if (a == 255) {
                    *dst = *spx;
                } else if (a) {
                    *dst = blend565(*dst, *spx, a);
                }
            }
        }
    } else {
        for (int y = ya; y < yb; y++) {
            const int row = (y - y0) * sw + (xa - x0);
            const uint16_t *spx = s->px + row;
            const uint8_t *sa = s->a + row;
            uint16_t *dst = s_cur + (y - s_y0) * LCD_W + xa;
            for (int n = xb - xa; n > 0; n--, spx++, sa++, dst++) {
                uint32_t a = ((uint32_t)(*sa) * alpha) >> 8;
                if (a) {
                    *dst = blend565(*dst, *spx, a);
                }
            }
        }
    }
}

void gfx_sprite(const sprite_t *s, float cx, float cy)
{
    gfx_sprite_alpha(s, cx, cy, 255);
}

void gfx_sprite_rot_alpha(const sprite_t *s, float cx, float cy, float angle, uint8_t alpha)
{
    if (alpha == 0) {
        return;
    }
    if (fabsf(angle) < 0.004f) {
        gfx_sprite_alpha(s, cx, cy, alpha);
        return;
    }
    const float c = cosf(angle), sn = sinf(angle);
    const float hw = s->w * 0.5f, hh = s->h * 0.5f;
    const float ex = fabsf(c) * hw + fabsf(sn) * hh;
    const float ey = fabsf(sn) * hw + fabsf(c) * hh;
    int ya = (int)floorf(cy - ey), yb = (int)ceilf(cy + ey);
    int xa = (int)floorf(cx - ex), xb = (int)ceilf(cx + ex);
    if (ya < s_y0) ya = s_y0;
    if (yb > s_y1) yb = s_y1;
    if (xa < 0) xa = 0;
    if (xb > LCD_W) xb = LCD_W;
    if (ya >= yb || xa >= xb) {
        return;
    }

    /* 16.16 fixed-point stepping along x: zero float math in inner loop. */
    const int32_t du_dx = (int32_t)lroundf(c * 65536.0f);
    const int32_t dv_dx = (int32_t)lroundf(-sn * 65536.0f);
    const unsigned sw = (unsigned)s->w;
    const unsigned sh = (unsigned)s->h;
    const uint16_t *spx = s->px;
    const uint8_t *sa = s->a;
    const float dx0 = (float)xa + 0.5f - cx;

    for (int y = ya; y < yb; y++) {
        const float dy = (float)y + 0.5f - cy;
        int32_t u = (int32_t)floorf((c * dx0 + sn * dy + hw) * 65536.0f);
        int32_t v = (int32_t)floorf((-sn * dx0 + c * dy + hh) * 65536.0f);
        uint16_t *dst = s_cur + (y - s_y0) * LCD_W + xa;

        if (alpha == 255) {
            for (int n = xb - xa; n > 0; n--, u += du_dx, v += dv_dx, dst++) {
                unsigned ui = (unsigned)(u >> 16);
                unsigned vi = (unsigned)(v >> 16);
                if (ui < sw && vi < sh) {
                    unsigned i = vi * sw + ui;
                    uint8_t a = sa[i];
                    if (a == 255) {
                        *dst = spx[i];
                    } else if (a) {
                        *dst = blend565(*dst, spx[i], a);
                    }
                }
            }
        } else {
            for (int n = xb - xa; n > 0; n--, u += du_dx, v += dv_dx, dst++) {
                unsigned ui = (unsigned)(u >> 16);
                unsigned vi = (unsigned)(v >> 16);
                if (ui < sw && vi < sh) {
                    unsigned i = vi * sw + ui;
                    uint32_t a = ((uint32_t)sa[i] * alpha) >> 8;
                    if (a) {
                        *dst = blend565(*dst, spx[i], a);
                    }
                }
            }
        }
    }
}

void gfx_sprite_rot(const sprite_t *s, float cx, float cy, float angle)
{
    gfx_sprite_rot_alpha(s, cx, cy, angle, 255);
}

/* ---------- 5x7 font ---------- */

static const char s_font_chars[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ.:!-/<>+%?'"
    "abcdefghijklmnopqrstuvwxyz_@#$&*()=,;\"[]{}~^`|\\";
static const uint8_t s_font[][7] = {
    {0b01110, 0b10001, 0b10011, 0b10101, 0b11001, 0b10001, 0b01110}, /* 0 */
    {0b00100, 0b01100, 0b00100, 0b00100, 0b00100, 0b00100, 0b01110}, /* 1 */
    {0b01110, 0b10001, 0b00001, 0b00010, 0b00100, 0b01000, 0b11111}, /* 2 */
    {0b11111, 0b00010, 0b00100, 0b00010, 0b00001, 0b10001, 0b01110}, /* 3 */
    {0b00010, 0b00110, 0b01010, 0b10010, 0b11111, 0b00010, 0b00010}, /* 4 */
    {0b11111, 0b10000, 0b11110, 0b00001, 0b00001, 0b10001, 0b01110}, /* 5 */
    {0b00110, 0b01000, 0b10000, 0b11110, 0b10001, 0b10001, 0b01110}, /* 6 */
    {0b11111, 0b00001, 0b00010, 0b00100, 0b01000, 0b01000, 0b01000}, /* 7 */
    {0b01110, 0b10001, 0b10001, 0b01110, 0b10001, 0b10001, 0b01110}, /* 8 */
    {0b01110, 0b10001, 0b10001, 0b01111, 0b00001, 0b00010, 0b01100}, /* 9 */
    {0b01110, 0b10001, 0b10001, 0b11111, 0b10001, 0b10001, 0b10001}, /* A */
    {0b11110, 0b10001, 0b10001, 0b11110, 0b10001, 0b10001, 0b11110}, /* B */
    {0b01110, 0b10001, 0b10000, 0b10000, 0b10000, 0b10001, 0b01110}, /* C */
    {0b11100, 0b10010, 0b10001, 0b10001, 0b10001, 0b10010, 0b11100}, /* D */
    {0b11111, 0b10000, 0b10000, 0b11110, 0b10000, 0b10000, 0b11111}, /* E */
    {0b11111, 0b10000, 0b10000, 0b11110, 0b10000, 0b10000, 0b10000}, /* F */
    {0b01110, 0b10001, 0b10000, 0b10111, 0b10001, 0b10001, 0b01111}, /* G */
    {0b10001, 0b10001, 0b10001, 0b11111, 0b10001, 0b10001, 0b10001}, /* H */
    {0b01110, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100, 0b01110}, /* I */
    {0b00111, 0b00010, 0b00010, 0b00010, 0b00010, 0b10010, 0b01100}, /* J */
    {0b10001, 0b10010, 0b10100, 0b11000, 0b10100, 0b10010, 0b10001}, /* K */
    {0b10000, 0b10000, 0b10000, 0b10000, 0b10000, 0b10000, 0b11111}, /* L */
    {0b10001, 0b11011, 0b10101, 0b10101, 0b10001, 0b10001, 0b10001}, /* M */
    {0b10001, 0b10001, 0b11001, 0b10101, 0b10011, 0b10001, 0b10001}, /* N */
    {0b01110, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01110}, /* O */
    {0b11110, 0b10001, 0b10001, 0b11110, 0b10000, 0b10000, 0b10000}, /* P */
    {0b01110, 0b10001, 0b10001, 0b10001, 0b10101, 0b10010, 0b01101}, /* Q */
    {0b11110, 0b10001, 0b10001, 0b11110, 0b10100, 0b10010, 0b10001}, /* R */
    {0b01111, 0b10000, 0b10000, 0b01110, 0b00001, 0b00001, 0b11110}, /* S */
    {0b11111, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100}, /* T */
    {0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01110}, /* U */
    {0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01010, 0b00100}, /* V */
    {0b10001, 0b10001, 0b10001, 0b10101, 0b10101, 0b10101, 0b01010}, /* W */
    {0b10001, 0b10001, 0b01010, 0b00100, 0b01010, 0b10001, 0b10001}, /* X */
    {0b10001, 0b10001, 0b10001, 0b01010, 0b00100, 0b00100, 0b00100}, /* Y */
    {0b11111, 0b00001, 0b00010, 0b00100, 0b01000, 0b10000, 0b11111}, /* Z */
    {0b00000, 0b00000, 0b00000, 0b00000, 0b00000, 0b01100, 0b01100}, /* . */
    {0b00000, 0b01100, 0b01100, 0b00000, 0b01100, 0b01100, 0b00000}, /* : */
    {0b00100, 0b00100, 0b00100, 0b00100, 0b00100, 0b00000, 0b00100}, /* ! */
    {0b00000, 0b00000, 0b00000, 0b11111, 0b00000, 0b00000, 0b00000}, /* - */
    {0b00000, 0b00001, 0b00010, 0b00100, 0b01000, 0b10000, 0b00000}, /* / */
    {0b00010, 0b00100, 0b01000, 0b10000, 0b01000, 0b00100, 0b00010}, /* < */
    {0b01000, 0b00100, 0b00010, 0b00001, 0b00010, 0b00100, 0b01000}, /* > */
    {0b00000, 0b00100, 0b00100, 0b11111, 0b00100, 0b00100, 0b00000}, /* + */
    {0b11001, 0b11010, 0b00010, 0b00100, 0b01000, 0b01011, 0b10011}, /* % */
    {0b01110, 0b10001, 0b00010, 0b00100, 0b00100, 0b00000, 0b00100}, /* ? */
    {0b00100, 0b00100, 0b01000, 0b00000, 0b00000, 0b00000, 0b00000}, /* ' */
    {0b00000, 0b00000, 0b01110, 0b00001, 0b01111, 0b10001, 0b01111}, /* a */
    {0b10000, 0b10000, 0b10110, 0b11001, 0b10001, 0b10001, 0b11110}, /* b */
    {0b00000, 0b00000, 0b01110, 0b10000, 0b10000, 0b10001, 0b01110}, /* c */
    {0b00001, 0b00001, 0b01101, 0b10011, 0b10001, 0b10001, 0b01111}, /* d */
    {0b00000, 0b00000, 0b01110, 0b10001, 0b11111, 0b10000, 0b01110}, /* e */
    {0b00110, 0b01001, 0b01000, 0b11100, 0b01000, 0b01000, 0b01000}, /* f */
    {0b00000, 0b01111, 0b10001, 0b10001, 0b01111, 0b00001, 0b01110}, /* g */
    {0b10000, 0b10000, 0b10110, 0b11001, 0b10001, 0b10001, 0b10001}, /* h */
    {0b00100, 0b00000, 0b01100, 0b00100, 0b00100, 0b00100, 0b01110}, /* i */
    {0b00010, 0b00000, 0b00110, 0b00010, 0b00010, 0b10010, 0b01100}, /* j */
    {0b10000, 0b10000, 0b10010, 0b10100, 0b11000, 0b10100, 0b10010}, /* k */
    {0b01100, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100, 0b01110}, /* l */
    {0b00000, 0b00000, 0b11010, 0b10101, 0b10101, 0b10001, 0b10001}, /* m */
    {0b00000, 0b00000, 0b10110, 0b11001, 0b10001, 0b10001, 0b10001}, /* n */
    {0b00000, 0b00000, 0b01110, 0b10001, 0b10001, 0b10001, 0b01110}, /* o */
    {0b00000, 0b00000, 0b11110, 0b10001, 0b11110, 0b10000, 0b10000}, /* p */
    {0b00000, 0b00000, 0b01101, 0b10011, 0b01111, 0b00001, 0b00001}, /* q */
    {0b00000, 0b00000, 0b10110, 0b11001, 0b10000, 0b10000, 0b10000}, /* r */
    {0b00000, 0b00000, 0b01110, 0b10000, 0b01110, 0b00001, 0b11110}, /* s */
    {0b01000, 0b01000, 0b11100, 0b01000, 0b01000, 0b01001, 0b00110}, /* t */
    {0b00000, 0b00000, 0b10001, 0b10001, 0b10001, 0b10011, 0b01101}, /* u */
    {0b00000, 0b00000, 0b10001, 0b10001, 0b10001, 0b01010, 0b00100}, /* v */
    {0b00000, 0b00000, 0b10001, 0b10001, 0b10101, 0b10101, 0b01010}, /* w */
    {0b00000, 0b00000, 0b10001, 0b01010, 0b00100, 0b01010, 0b10001}, /* x */
    {0b00000, 0b00000, 0b10001, 0b10001, 0b01111, 0b00001, 0b01110}, /* y */
    {0b00000, 0b00000, 0b11111, 0b00010, 0b00100, 0b01000, 0b11111}, /* z */
    {0b00000, 0b00000, 0b00000, 0b00000, 0b00000, 0b00000, 0b11111}, /* _ */
    {0b01110, 0b10001, 0b10111, 0b10101, 0b10111, 0b10000, 0b01110}, /* @ */
    {0b01010, 0b01010, 0b11111, 0b01010, 0b11111, 0b01010, 0b01010}, /* # */
    {0b00100, 0b01111, 0b10100, 0b01110, 0b00101, 0b11110, 0b00100}, /* $ */
    {0b01100, 0b10010, 0b10100, 0b01000, 0b10101, 0b10010, 0b01101}, /* & */
    {0b00000, 0b00100, 0b10101, 0b01110, 0b10101, 0b00100, 0b00000}, /* sym */
    {0b00010, 0b00100, 0b01000, 0b01000, 0b01000, 0b00100, 0b00010}, /* ( */
    {0b01000, 0b00100, 0b00010, 0b00010, 0b00010, 0b00100, 0b01000}, /* ) */
    {0b00000, 0b00000, 0b11111, 0b00000, 0b11111, 0b00000, 0b00000}, /* = */
    {0b00000, 0b00000, 0b00000, 0b00000, 0b01100, 0b00100, 0b01000}, /* , */
    {0b00000, 0b01100, 0b01100, 0b00000, 0b01100, 0b00100, 0b01000}, /* ; */
    {0b01010, 0b01010, 0b01010, 0b00000, 0b00000, 0b00000, 0b00000}, /* " */
    {0b01110, 0b01000, 0b01000, 0b01000, 0b01000, 0b01000, 0b01110}, /* [ */
    {0b01110, 0b00010, 0b00010, 0b00010, 0b00010, 0b00010, 0b01110}, /* ] */
    {0b00010, 0b00100, 0b00100, 0b01000, 0b00100, 0b00100, 0b00010}, /* { */
    {0b01000, 0b00100, 0b00100, 0b00010, 0b00100, 0b00100, 0b01000}, /* } */
    {0b00000, 0b00000, 0b01000, 0b10101, 0b00010, 0b00000, 0b00000}, /* ~ */
    {0b00100, 0b01010, 0b10001, 0b00000, 0b00000, 0b00000, 0b00000}, /* ^ */
    {0b01000, 0b00100, 0b00010, 0b00000, 0b00000, 0b00000, 0b00000}, /* ` */
    {0b00100, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100}, /* | */
    {0b00000, 0b10000, 0b01000, 0b00100, 0b00010, 0b00001, 0b00000}, /* sym */
};

static const uint8_t *glyph(char ch)
{
    const char *p = strchr(s_font_chars, ch);
    return (p && ch) ? s_font[p - s_font_chars] : NULL;
}

int gfx_text_width(const char *s, int scale)
{
    int n = (int)strlen(s);
    return n ? n * 6 * scale - scale : 0;
}

void gfx_text(int x, int y, const char *s, int scale, uint16_t c)
{
    if (y + 7 * scale <= s_y0 - 2 || y >= s_y1 + 2) {
        return;
    }
    /* light text gets a dark outline so it reads on a bright sky or sun too */
    const uint16_t v = (uint16_t)((c >> 8) | (c << 8));                  /* colours are stored byte-swapped */
    const int lum = ((v >> 11) & 31) * 2 + ((v >> 5) & 63) + (v & 31);   /* 0..156 */
    const int o = lum < 60 ? 0 : scale >= 4 ? 2 : 1;
    for (int pass = o ? 0 : 1; pass < 2; pass++) {
        const int e = pass ? 0 : o;
        const uint16_t pc = pass ? c : RGB(8, 10, 22);
        int px = x;
        for (const char *p = s; *p; p++, px += 6 * scale) {
            const uint8_t *g = glyph(*p);
            if (!g) {
                continue;
            }
            for (int r = 0; r < 7; r++) {
                for (int col = 0; col < 5; col++) {
                    if (g[r] & (0x10 >> col)) {
                        gfx_fill_rect(px + col * scale - e, y + r * scale - e, scale + 2 * e, scale + 2 * e, pc);
                    }
                }
            }
        }
    }
}

void gfx_text_c(int cx, int y, const char *s, int scale, uint16_t c)
{
    int x = cx - gfx_text_width(s, scale) / 2;
    int sh = scale / 2 > 0 ? scale / 2 : 1;
    gfx_text(x + sh, y + sh, s, scale, RGB(0, 0, 0));
    gfx_text(x, y, s, scale, c);
}
