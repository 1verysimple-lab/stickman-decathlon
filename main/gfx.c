/*
 * Tiny strip renderer. The 480x480 frame is drawn in 48-row strips into two
 * internal DMA buffers: the CPU paints one while the other is on the wire.
 * Every primitive clips to the current strip.
 */

#include <math.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "board.h"
#include "gfx.h"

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
    for (int y0 = 0; y0 < LCD_H; y0 += STRIP_H) {
        s_cur = s_buf[s_idx];
        s_y0 = y0;
        s_y1 = y0 + STRIP_H;
        render();
        board_lcd_draw(s_y0, s_y1, s_cur);
        s_idx ^= 1;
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

void gfx_fill_rect(int x, int y, int w, int h, uint16_t c)
{
    int ya = y < s_y0 ? s_y0 : y;
    int yb = (y + h) > s_y1 ? s_y1 : (y + h);
    for (int yy = ya; yy < yb; yy++) {
        hline(x, x + w - 1, yy, c);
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

/* Blend byte-swapped RGB565 `src` over `dst` with alpha a (0..255). */
static inline uint16_t blend565(uint16_t dst, uint16_t src, uint32_t a)
{
    uint32_t d = (uint16_t)((dst >> 8) | (dst << 8));
    uint32_t s = (uint16_t)((src >> 8) | (src << 8));
    uint32_t ia = 255 - a;
    uint32_t r = (((s >> 11) & 31) * a + ((d >> 11) & 31) * ia + 127) / 255;
    uint32_t g = (((s >> 5) & 63) * a + ((d >> 5) & 63) * ia + 127) / 255;
    uint32_t b = ((s & 31) * a + (d & 31) * ia + 127) / 255;
    uint16_t v = (uint16_t)((r << 11) | (g << 5) | b);
    return (uint16_t)((v >> 8) | (v << 8));
}

static inline void put_px(int x, int y, uint16_t c, uint8_t a)
{
    if (a == 0) {
        return;
    }
    uint16_t *p = s_cur + (y - s_y0) * LCD_W + x;
    *p = (a == 255) ? c : blend565(*p, c, a);
}

void gfx_sprite(const sprite_t *s, float cx, float cy)
{
    const int x0 = (int)lroundf(cx - s->w * 0.5f);
    const int y0 = (int)lroundf(cy - s->h * 0.5f);
    int ya = y0 < s_y0 ? s_y0 : y0;
    int yb = (y0 + s->h) > s_y1 ? s_y1 : (y0 + s->h);
    int xa = x0 < 0 ? 0 : x0;
    int xb = (x0 + s->w) > LCD_W ? LCD_W : (x0 + s->w);
    for (int y = ya; y < yb; y++) {
        const int row = (y - y0) * s->w;
        for (int x = xa; x < xb; x++) {
            const int i = row + (x - x0);
            put_px(x, y, s->px[i], s->a[i]);
        }
    }
}

void gfx_sprite_rot(const sprite_t *s, float cx, float cy, float angle)
{
    const float c = cosf(angle), sn = sinf(angle);
    const float hw = s->w * 0.5f, hh = s->h * 0.5f;
    /* Screen-space bounding box of the rotated sprite. */
    const float ex = fabsf(c) * hw + fabsf(sn) * hh;
    const float ey = fabsf(sn) * hw + fabsf(c) * hh;
    int ya = (int)floorf(cy - ey), yb = (int)ceilf(cy + ey);
    int xa = (int)floorf(cx - ex), xb = (int)ceilf(cx + ex);
    if (ya < s_y0) {
        ya = s_y0;
    }
    if (yb > s_y1) {
        yb = s_y1;
    }
    if (xa < 0) {
        xa = 0;
    }
    if (xb > LCD_W) {
        xb = LCD_W;
    }
    for (int y = ya; y < yb; y++) {
        const float dy = y + 0.5f - cy;
        for (int x = xa; x < xb; x++) {
            const float dx = x + 0.5f - cx;
            /* Inverse-rotate the screen pixel back into sprite space (nearest sample). */
            const int u = (int)floorf(c * dx + sn * dy + hw);
            const int v = (int)floorf(-sn * dx + c * dy + hh);
            if (u < 0 || v < 0 || u >= s->w || v >= s->h) {
                continue;
            }
            const int i = v * s->w + u;
            put_px(x, y, s->px[i], s->a[i]);
        }
    }
}

/* ---------- 5x7 font ---------- */

static const char s_font_chars[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ.:!-/<>+";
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
};

static const uint8_t *glyph(char ch)
{
    if (ch >= 'a' && ch <= 'z') {
        ch = (char)(ch - 'a' + 'A');
    }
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
    if (y + 7 * scale <= s_y0 || y >= s_y1) {
        return;
    }
    for (; *s; s++, x += 6 * scale) {
        const uint8_t *g = glyph(*s);
        if (!g) {
            continue;
        }
        for (int r = 0; r < 7; r++) {
            for (int col = 0; col < 5; col++) {
                if (g[r] & (0x10 >> col)) {
                    gfx_fill_rect(x + col * scale, y + r * scale, scale, scale, c);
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
