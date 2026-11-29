#include <math.h>
#include <string.h>
#include "gfx.h"
#include "board.h"
#include "arena.h"
#include "replay.h"

#define REPLAY_MAX 600

typedef struct {
    float t, hx, hy, scale, rot, bgx, bgy;
    stick_pose_t p;
} frame_t;

static frame_t s_f[REPLAY_MAX];
static int s_n;
static float s_pt, s_speed, s_skip_t;
static int s_cur;

void replay_clear(void)
{
    s_n = 0;
}

void replay_rec(float t, float hx, float hy, float scale, float rot, float bgx, float bgy, const stick_pose_t *p)
{
    if (s_n >= REPLAY_MAX) {
        return;
    }
    s_f[s_n++] = (frame_t){.t = t, .hx = hx, .hy = hy, .scale = scale, .rot = rot, .bgx = bgx, .bgy = bgy, .p = *p};
}

int replay_frames(void)
{
    return s_n;
}

void replay_start(float speed)
{
    s_speed = speed;
    s_pt = s_n ? s_f[0].t : 0.0f;
    s_cur = 0;
    s_skip_t = 0.0f;
}

bool replay_update(float dt, const ev_input_t *in)
{
    if (s_n == 0) {
        return true;
    }
    s_skip_t += dt;
    s_pt += dt * s_speed;
    while (s_cur + 1 < s_n && s_f[s_cur + 1].t <= s_pt) {
        s_cur++;
    }
    if (s_skip_t > 0.4f && (in->tap || in->btn_ai || in->btn_boot)) {
        return true;
    }
    return s_cur >= s_n - 1 && s_pt > s_f[s_n - 1].t + 0.6f;   /* hold the last frame a moment */
}

void replay_render(const char *title)
{
    gfx_fill_rect(0, 0, LCD_W, LCD_H, RGB(14, 22, 44));
    if (s_n == 0) {
        return;
    }
    const frame_t *f = &s_f[s_cur];
    /* scrolling grid so speed and falling still read without the scenery */
    const int gx = ((int)f->bgx % 60 + 60) % 60, gy = ((int)f->bgy % 60 + 60) % 60;
    for (int x = -gx; x < LCD_W; x += 60) {
        gfx_fill_rect(x, 0, 1, LCD_H, RGB(30, 44, 80));
    }
    for (int y = -gy; y < LCD_H; y += 60) {
        gfx_fill_rect(0, y, LCD_W, 1, RGB(30, 44, 80));
    }
    stick_style(stick_player_band(), NULL);
    stick_draw_rot(f->hx, f->hy, f->scale, &f->p, f->rot, stick_player_body(), C_WHITE);

    if (arena_rows(0, 50)) {
        if (((int)(s_skip_t * 2.5f)) & 1) {
            gfx_fill_circle(26, 26, 8, C_RED);
        }
        gfx_text(42, 18, "REPLAY", 3, C_WHITE);
        if (title) {
            gfx_text(LCD_W - 16 - gfx_text_width(title, 2), 20, title, 2, C_GOLD);
        }
    }
    gfx_text_c(240, 452, "TAP TO SKIP", 2, C_GREY);
}
