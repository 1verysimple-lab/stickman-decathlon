#pragma once

#include <stdint.h>

/* RGB565, pre byte-swapped for the panel's big-endian SPI order. */
#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) | ((g) >> 5)) | (((((g) << 3) & 0xE0) | ((b) >> 3)) << 8)))

/** Image with per-pixel alpha (generated from the PNGs in art/ by tools/png2sprite.py). */
typedef struct {
    int w, h;
    const uint16_t *px;   /* RGB565, byte-swapped like RGB() */
    const uint8_t *a;     /* 0 = clear, 255 = solid */
} sprite_t;

void gfx_init(void);

/** Draw a sprite centred on (cx, cy), alpha-blended. */
void gfx_sprite(const sprite_t *s, float cx, float cy);
/** Draw a sprite with global opacity `alpha` (0..255) — e.g. for ghost kayak. */
void gfx_sprite_alpha(const sprite_t *s, float cx, float cy, uint8_t alpha);
/** Draw a sprite rotated by `angle` radians (clockwise) about its centre at (cx, cy). */
void gfx_sprite_rot(const sprite_t *s, float cx, float cy, float angle);
/** Rotated sprite with global opacity `alpha` (0..255), fast 16.16 fixed-point inner loop. */
void gfx_sprite_rot_alpha(const sprite_t *s, float cx, float cy, float angle, uint8_t alpha);

/** Render the frame strip by strip: `render` is called once per strip and must paint every pixel. */
void gfx_present(void (*render)(void));

/** Rows covered by the strip currently being rendered, [y0, y1). Use for culling. */
int gfx_clip_y0(void);
int gfx_clip_y1(void);

void gfx_fill_rect(int x, int y, int w, int h, uint16_t c);
void gfx_fill_rect_alpha(int x, int y, int w, int h, uint16_t c, uint8_t alpha);
void gfx_fill_ellipse(float cx, float cy, float rx, float ry, uint16_t c);
void gfx_fill_circle(float cx, float cy, float r, uint16_t c);
void gfx_fill_circle_alpha(float cx, float cy, float r, uint16_t c, uint8_t alpha);
/** Hollow ring (for expanding water ripples), alpha-blended. */
void gfx_ring_alpha(float cx, float cy, float r, float thickness, uint16_t c, uint8_t alpha);
void gfx_fill_quad(const float xs[4], const float ys[4], uint16_t c);
void gfx_line(float x0, float y0, float x1, float y1, float w, uint16_t c);

int gfx_text_width(const char *s, int scale);
void gfx_text(int x, int y, const char *s, int scale, uint16_t c);
/** Centered on cx, with a drop shadow. */
void gfx_text_c(int cx, int y, const char *s, int scale, uint16_t c);
