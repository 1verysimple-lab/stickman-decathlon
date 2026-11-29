/*
 * Event 2: TRACK CYCLING 750 M: three laps of a 250 m oval, seen from above.
 *
 * Straights: pedal by tilting left / right in rhythm (same as the kayak).
 * Bends: no pedalling. The bike coasts and drifts out, so you steer it
 * in with a held tilt. The inside line is shorter, but running onto the apron
 * or into the outer rail costs a lot of speed. Rumble + tone tell you how far
 * off the line you are, so you can ride the bends without watching.
 * Three CPU riders; once you have a record they pace themselves on it.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "board.h"
#include "gfx.h"
#include "audio.h"
#include "motion.h"
#include "event.h"
#include "arena.h"

static const char *TAG = "cycle";

/* oval geometry (pixels): straights along x, bends on the left and right */
#define OV_CX     240.0f
#define OV_CY     280.0f
#define OV_L      120.0f            /* half straight length */
#define OV_R      84.0f             /* racing line radius in the bends */
#define OV_HW     27.0f             /* half track width */
#define OV_P      (4.0f * OV_L + 6.28318f * OV_R)   /* lap, px */
#define LAP_M     250.0f
#define LAPS      3
#define DIST      (LAPS * LAP_M)
#define M2PX      (OV_P / LAP_M)
#define R_M       (OV_R / M2PX)     /* bend radius in metres (~21 m) */

#define VTOP      17.0f             /* m/s on the straights at full cadence */
#define COAST     0.035f            /* speed lost per second when coasting through a bend */
#define DRIFT_K   4.2f              /* px/s outward per m/s^2 of cornering */
#define STEER_K   95.0f             /* px/s inward at full steering tilt */
#define STEER_MAX 0.45f             /* radians of tilt for full steering */
#define STEER_SIGN (-1.0f)          /* tilting right gives negative roll (as in the ring track) */
#define LINE_OK   9.0f              /* |offset| inside this is "on the line" */
#define EDGE      21.0f             /* |offset| beyond this hits the apron / rail */
#define NRIVAL    3

typedef enum { PH_READY, PH_RIDE, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t, race_t;
    tiltrun_t tr;
    float s;            /* distance along the racing line, px (from the finish line) */
    float v;            /* m/s */
    float off, off_v;   /* sideways offset from the racing line (+ = outward), px */
    float gust;
    int lap;
    bool bend;
    float rumble_t;
    float pedal_ph;
    float fin;
    int edge_hits;
    bool on_edge;
    struct { float T, vm, d, fin, lane; uint16_t col; } rv[NRIVAL];
    const char *msg;
    float msg_t;
    uint16_t msg_col;
} C;

static void msg(const char *m, uint16_t c, float t)
{
    C.msg = m;
    C.msg_col = c;
    C.msg_t = t;
}

/* Position on the oval for distance s (px along the racing line) and offset o
 * (+ outward). Travel is clockwise on screen, starting at the middle of the
 * top straight. Returns the heading as a unit vector too. */
static void oval_at(float s, float o, float *x, float *y, float *hx, float *hy, bool *bend)
{
    s = fmodf(s, OV_P);
    if (s < 0.0f) {
        s += OV_P;
    }
    const float arc = 3.14159f * OV_R;
    const float seg[4] = {OV_L, arc, 2.0f * OV_L, arc};
    bool b = false;
    if (s < seg[0]) {                                   /* top straight, right half */
        *x = OV_CX + s;
        *y = OV_CY - OV_R - o;
        *hx = 1.0f, *hy = 0.0f;
    } else if ((s -= seg[0]) < seg[1]) {                /* right bend, top to bottom */
        const float a = s / OV_R;
        *x = OV_CX + OV_L + sinf(a) * (OV_R + o);
        *y = OV_CY - cosf(a) * (OV_R + o);
        *hx = cosf(a), *hy = sinf(a);
        b = true;
    } else if ((s -= seg[1]) < seg[2]) {                /* bottom straight, right to left */
        *x = OV_CX + OV_L - s;
        *y = OV_CY + OV_R + o;
        *hx = -1.0f, *hy = 0.0f;
    } else if ((s -= seg[2]) < seg[3]) {                /* left bend, bottom to top */
        const float a = s / OV_R + 3.14159f;
        *x = OV_CX - OV_L + sinf(a) * (OV_R + o);
        *y = OV_CY - cosf(a) * (OV_R + o);
        *hx = cosf(a), *hy = sinf(a);
        b = true;
    } else {                                            /* top straight, left half */
        s -= seg[3];
        *x = OV_CX - OV_L + s;
        *y = OV_CY - OV_R - o;
        *hx = 1.0f, *hy = 0.0f;
    }
    if (bend) {
        *bend = b;
    }
}

static float my_dist(void)
{
    return C.s / M2PX;
}

static void start(void)
{
    memset(&C, 0, sizeof(C));
    C.fin = -1.0f;
    static const float T0[NRIVAL] = {50.0f, 54.0f, 60.0f};
    float T[NRIVAL];
    arena_rival_times(EV_CYCLE, T0, T);
    const uint16_t col[NRIVAL] = {RGB(229, 57, 53), RGB(60, 140, 255), RGB(200, 90, 240)};
    const float lane[NRIVAL] = {-14.0f, 6.0f, 15.0f};
    for (int i = 0; i < NRIVAL; i++) {
        C.rv[i].T = T[i] * (1.0f + (arena_frand() - 0.5f) * 0.03f);
        const float tau = 2.5f;
        C.rv[i].vm = DIST / (C.rv[i].T - tau * (1.0f - expf(-C.rv[i].T / tau)));
        C.rv[i].fin = -1.0f;
        C.rv[i].col = col[i];
        C.rv[i].lane = lane[i];
    }
    msg("HOLD STILL", C_WHITE, 99.0f);
}

static void bend_feedback(float dt)
{
    /* rumble strip: pulses get faster the further you are off the line;
     * high tick = drifting out, low tick = too far in */
    const float a = fabsf(C.off);
    if (a < LINE_OK) {
        C.rumble_t = 0.0f;
        return;
    }
    C.rumble_t -= dt;
    if (C.rumble_t <= 0.0f) {
        const float k = arena_clampf((a - LINE_OK) / (EDGE - LINE_OK), 0.0f, 1.0f);
        C.rumble_t = 0.28f - 0.2f * k;
        static const uint16_t p[] = {18};
        board_haptic_pattern(p, 1, 0.45f + 0.5f * k);
        if (C.off > 0.0f) {
            audio_tone(1100.0f + 500.0f * k, 1100.0f + 500.0f * k, 30, 0.25f);
        } else {
            audio_tone(330.0f, 300.0f, 30, 0.25f);
        }
    }
}

static bool update(float dt, const ev_input_t *in)
{
    C.t += dt;
    if (C.msg_t > 0.0f) {
        C.msg_t -= dt;
    }

    switch (C.ph) {
    case PH_READY:
        if (C.t > 1.2f && C.t - dt <= 1.2f) {
            tiltrun_reset(&C.tr);
            msg("READY...", C_WHITE, 99.0f);
            audio_tone(700.0f, 700.0f, 120, 0.5f);
        }
        if (C.t > 2.2f) {
            C.ph = PH_RIDE;
            C.t = 0.0f;
            msg("GO! PEDAL!", C_GREEN, 1.0f);
            audio_tone(1500.0f, 1500.0f, 220, 0.7f);
            board_vibrate(120);
        }
        break;

    case PH_RIDE: {
        C.race_t += dt;
        float x, y, hx, hy;
        bool bend;
        oval_at(C.s, 0.0f, &x, &y, &hx, &hy, &bend);

        if (bend != C.bend) {
            C.bend = bend;
            if (bend) {
                msg("STEER!", C_CYAN, 0.9f);
                audio_tone(900.0f, 500.0f, 160, 0.45f);       /* falling swoop: lean in */
                static const uint16_t p[] = {160};
                board_haptic_pattern(p, 1, 0.8f);
            } else {
                msg("PEDAL!", C_GREEN, 0.8f);
                audio_tone(600.0f, 1200.0f, 120, 0.45f);      /* rising: go */
                static const uint16_t p[] = {30, 60, 30};
                board_haptic_pattern(p, 3, 0.8f);
                C.tr.side = 0;                                /* either side starts the stroke */
                C.tr.strides = 0;                             /* first stroke restarts the rhythm */
            }
        }

        if (!bend) {
            C.v = tiltrun_update(&C.tr, C.v, VTOP, dt);
            C.off *= expf(-dt * 1.2f);                         /* straighten up */
            C.pedal_ph += dt * (2.0f + C.v * 0.6f);
        } else {
            /* coast, and keep the rhythm clock running so the first stride after is sane */
            C.tr.t += dt;
            C.tr.cad *= expf(-dt * 0.4f);
            C.v *= expf(-dt * COAST);
            const float steer = arena_clampf(STEER_SIGN * (motion_roll() - C.tr.center) / STEER_MAX, -1.0f, 1.0f);
            C.gust += (-C.gust * 1.5f + (arena_frand() - 0.5f) * 220.0f) * dt;
            const float drift = DRIFT_K * C.v * C.v / R_M;        /* outward */
            C.off_v = drift - STEER_K * steer + C.gust;
            C.off += C.off_v * dt;
            bend_feedback(dt);
        }

        /* apron (inside) / rail (outside) */
        if (fabsf(C.off) > EDGE) {
            const bool outside = C.off > 0.0f;
            C.off = outside ? EDGE : -EDGE;
            C.v *= expf(-dt * (outside ? 0.9f : 0.6f));
            if (!C.on_edge) {
                C.on_edge = true;
                C.edge_hits++;
                msg(outside ? "RAIL!" : "APRON!", C_RED, 0.6f);
                static const uint16_t p[] = {70, 40, 70};
                board_haptic_pattern(p, 3, 1.0f);
                audio_tone(outside ? 220.0f : 160.0f, 120.0f, 120, 0.4f);
            }
        } else {
            C.on_edge = false;
        }

        /* the inside line is shorter: progress along the racing line scales with R / (R + off) */
        const float k = bend ? OV_R / (OV_R + C.off) : 1.0f;
        C.s += C.v * M2PX * k * dt;

        const int lap = (int)(my_dist() / LAP_M);
        if (lap > C.lap) {
            C.lap = lap;
            if (C.lap == LAPS - 1) {
                msg("LAST LAP!", C_GOLD, 1.0f);
                audio_tone(1320.0f, 1320.0f, 300, 0.6f);
            } else if (C.lap < LAPS) {
                static char buf[16];
                snprintf(buf, sizeof(buf), "LAP %d", C.lap + 1);
                msg(buf, C_CYAN, 0.8f);
                audio_tone(880.0f, 1175.0f, 100, 0.4f);
            }
        }
        if (my_dist() >= DIST) {
            C.fin = C.race_t;
            C.ph = PH_DONE;
            C.t = 0.0f;
            audio_play(SND_HORN, 0.45f);
            board_vibrate(250);
            static char buf[16];
            snprintf(buf, sizeof(buf), "%.2f S", C.fin);
            msg(buf, C_YELLOW, 99.0f);
            ESP_LOGI(TAG, "finish %.2f s, edge hits %d", C.fin, C.edge_hits);
        }
        break;
    }

    case PH_DONE:
        C.race_t += dt;
        C.v *= expf(-dt * 0.8f);
        C.s += C.v * M2PX * dt;
        C.off *= expf(-dt * 2.0f);
        if ((C.t > 1.0f && (in->tap || in->btn_ai || in->btn_boot)) || C.t > 4.5f) {
            return true;
        }
        break;
    }

    if (C.ph != PH_READY) {
        for (int i = 0; i < NRIVAL; i++) {
            if (C.rv[i].fin < 0.0f) {
                const float tt = C.race_t, tau = 2.5f;
                C.rv[i].d = C.rv[i].vm * (tt - tau * (1.0f - expf(-tt / tau)));
                if (C.rv[i].d >= DIST) {
                    C.rv[i].d = DIST;
                    C.rv[i].fin = C.race_t;
                }
            } else {
                C.rv[i].d += 8.0f * dt;   /* roll on past the line */
            }
        }
    }
    return false;
}

/* ---------- drawing ---------- */

static void draw_oval(float r, uint16_t c)
{
    gfx_fill_circle(OV_CX - OV_L, OV_CY, r, c);
    gfx_fill_circle(OV_CX + OV_L, OV_CY, r, c);
    gfx_fill_rect((int)(OV_CX - OV_L), (int)(OV_CY - r), (int)(2.0f * OV_L), (int)(2.0f * r) + 1, c);
}

static void draw_rider(float s, float o, uint16_t jersey, float ph, bool me)
{
    float x, y, hx, hy;
    oval_at(s, o, &x, &y, &hx, &hy, NULL);
    const float px = -hy, py = hx;    /* sideways */
    if (!arena_rows((int)y - 16, (int)y + 16)) {
        return;
    }
    if (me) {
        gfx_fill_circle_alpha(x, y, 15.0f, C_YELLOW, 70);
    }
    /* bike: two wheels in line */
    gfx_line(x - hx * 11.0f, y - hy * 11.0f, x + hx * 11.0f, y + hy * 11.0f, 3.0f, C_BLACK);
    gfx_fill_ellipse(x + hx * 9.0f, y + hy * 9.0f, 3.0f, 3.0f, RGB(40, 40, 40));
    gfx_fill_ellipse(x - hx * 9.0f, y - hy * 9.0f, 3.0f, 3.0f, RGB(40, 40, 40));
    /* knees pumping out to the sides */
    const float k = sinf(ph) * 3.0f;
    gfx_line(x, y, x + px * 5.0f + hx * k, y + py * 5.0f + hy * k, 2.5f, C_BLACK);
    gfx_line(x, y, x - px * 5.0f - hx * k, y - py * 5.0f - hy * k, 2.5f, C_BLACK);
    /* back, arms to the bars, head */
    gfx_line(x - hx * 3.0f, y - hy * 3.0f, x + hx * 4.0f, y + hy * 4.0f, 5.0f, jersey);
    gfx_line(x + hx * 3.0f + px * 3.0f, y + hy * 3.0f + py * 3.0f, x + hx * 8.0f + px * 3.5f, y + hy * 8.0f + py * 3.5f, 1.5f, C_BLACK);
    gfx_line(x + hx * 3.0f - px * 3.0f, y + hy * 3.0f - py * 3.0f, x + hx * 8.0f - px * 3.5f, y + hy * 8.0f - py * 3.5f, 1.5f, C_BLACK);
    gfx_fill_circle(x + hx * 5.0f, y + hy * 5.0f, 3.6f, C_BLACK);
    gfx_fill_circle(x + hx * 5.0f, y + hy * 5.0f, 2.6f, jersey);
}

static void render(void)
{
    char buf[28];
    gfx_fill_rect(0, 0, LCD_W, LCD_H, C_GRASS);
    if (arena_rows((int)(OV_CY - OV_R - OV_HW - 12), (int)(OV_CY + OV_R + OV_HW + 12))) {
        draw_oval(OV_R + OV_HW + 6.0f, RGB(230, 230, 235));     /* outer rail */
        draw_oval(OV_R + OV_HW, RGB(200, 150, 100));            /* wooden boards */
        draw_oval(OV_R + LINE_OK, RGB(214, 165, 115));          /* lighter racing band */
        draw_oval(OV_R - LINE_OK, RGB(200, 150, 100));
        draw_oval(OV_R - EDGE + 2.0f, RGB(70, 120, 200));       /* blue apron */
        draw_oval(OV_R - OV_HW, C_GRASS_D);                     /* infield */
        /* black racing line, dotted */
        for (float s = 0.0f; s < OV_P; s += 14.0f) {
            float x, y, hx, hy;
            oval_at(s, 0.0f, &x, &y, &hx, &hy, NULL);
            gfx_fill_circle(x, y, 1.3f, C_BLACK);
        }
        /* finish line: middle of the top straight */
        gfx_fill_rect((int)OV_CX - 2, (int)(OV_CY - OV_R - OV_HW), 4, (int)(2.0f * OV_HW), C_WHITE);
        gfx_fill_rect((int)OV_CX - 2, (int)(OV_CY - OV_R - OV_HW), 4, 6, C_BLACK);
    }

    for (int i = 0; i < NRIVAL; i++) {
        draw_rider(C.rv[i].d * M2PX, C.rv[i].lane, C.rv[i].col, C.race_t * 9.0f + i, false);
    }
    if (C.ph != PH_READY || C.t > 0.3f) {
        draw_rider(C.s, C.off, C_YELLOW, C.pedal_ph, true);
    }

    /* HUD */
    if (arena_rows(0, 100)) {
        gfx_text(16, 12, "CYCLING 750 M", 2, C_WHITE);
        snprintf(buf, sizeof(buf), "%.2f", C.fin >= 0.0f ? C.fin : C.race_t);
        gfx_text(16, 34, buf, 3, C_WHITE);
        snprintf(buf, sizeof(buf), "LAP %d/%d", C.lap < LAPS ? C.lap + 1 : LAPS, LAPS);
        gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 12, buf, 2, C_WHITE);
        int place = 1;
        for (int i = 0; i < NRIVAL; i++) {
            if (C.rv[i].d > my_dist()) {
                place++;
            }
        }
        snprintf(buf, sizeof(buf), "%d%s PLACE", place, place == 1 ? "ST" : place == 2 ? "ND" : place == 3 ? "RD" : "TH");
        gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 34, buf, 2, place == 1 ? C_GOLD : C_WHITE);
        /* speed bar */
        const int w = (int)(200.0f * arena_clampf(C.v / VTOP, 0.0f, 1.1f));
        gfx_fill_rect(16, 72, 204, 10, C_DARK);
        gfx_fill_rect(18, 74, w, 6, C.bend ? C_CYAN : C_GREEN);
        snprintf(buf, sizeof(buf), "%d KM/H", (int)(C.v * 3.6f));
        gfx_text(230, 70, buf, 2, C_WHITE);
    }
    /* the infield is a good place for messages and the steering / pedal meter */
    if (C.ph == PH_RIDE && arena_rows((int)OV_CY - 40, (int)OV_CY + 40)) {
        if (C.bend) {
            /* where you are across the track: centre tick = racing line */
            const int x0 = (int)OV_CX - 90, w = 180;
            gfx_fill_rect(x0, (int)OV_CY + 18, w, 10, C_DARK);
            gfx_fill_rect(x0 + w / 2 - (int)(LINE_OK / EDGE * w / 2), (int)OV_CY + 20,
                          (int)(LINE_OK / EDGE * w), 6, RGB(40, 120, 60));
            const int mx = x0 + w / 2 + (int)(arena_clampf(C.off / EDGE, -1.0f, 1.0f) * (w / 2 - 3));
            gfx_fill_rect(mx - 3, (int)OV_CY + 16, 6, 14, fabsf(C.off) < LINE_OK ? C_GREEN : C_RED);
            gfx_text_c((int)OV_CX, (int)OV_CY + 34, "IN       OUT", 1, C_WHITE);
        } else {
            tiltrun_meter(&C.tr, (int)OV_CX - 110, (int)OV_CY + 20);
        }
    }
    if (C.msg && C.msg_t > 0.0f && arena_rows((int)OV_CY - 30, (int)OV_CY + 10)) {
        gfx_text_c((int)OV_CX, (int)OV_CY - 22, C.msg, C.ph == PH_DONE ? 3 : 2, C.msg_col);
    }
}

static float result(void)
{
    return C.fin;
}

const event_def_t ev_cycle = {
    .name = "CYCLING 750 M",
    .how = {"STRAIGHTS: TILT L/R TO PEDAL", "BENDS: HOLD A TILT TO STEER", "STAY ON THE BLACK LINE", "3 LAPS - INSIDE IS SHORTER"},
    .lower_better = true,
    .unit = "S",
    .pts_zero = 120.0f,
    .pts_ref = 50.0f,
    .start = start,
    .update = update,
    .render = render,
    .result = result,
};
