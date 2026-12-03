/*
 * Event 2: TRACK CYCLING 750 M: three laps of a 250 m oval, seen from above.
 *
 * Straights: pedal by tilting left / right, one tilt per pedal stroke. The
 * bike is heavy: from standstill the strokes must be slow and long, and the
 * ideal cadence speeds up as you gain speed. Each stroke is rated like the
 * kayak (PERFECT / GOOD / TOO FAST / TOO SLOW); a run of PERFECTs builds a
 * combo bonus, so at top speed the job is holding the rhythm.
 * Bends: no pedalling. The bike coasts and drifts out, so you steer it in with
 * a held tilt. The inside line is shorter; the apron and the rail cost speed,
 * but never all of it, so you always roll out of the bend.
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
#include "rewind.h"
#include "arena.h"
#include "ghost.h"
#include "countries.h"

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

/* pedalling (tuned offline: perfect rhythm reaches 90% of top speed in ~21 s,
 * finishes in ~57 s; pedalling at 0.65x or 1.5x the ideal rhythm costs 15-40 s) */
#define VTOP      17.0f             /* m/s: "top speed" (61 km/h) */
#define VCAP      19.0f             /* strokes stop adding speed here */
#define K_PEDAL   2.2f              /* speed from one perfect stroke (before efficiency) */
#define DRAG_L    0.012f
#define DRAG_Q    0.0016f
#define PEDAL_TH  0.22f             /* tilt (rad) that counts as a stroke */
#define COMBO_MAX 10

/* steering in the bends */
#define DRIFT_K   4.2f              /* px/s outward per m/s^2 of cornering */
#define STEER_K   95.0f             /* px/s inward at full steering tilt */
#define STEER_MAX 0.45f             /* radians of tilt for full steering */
#define STEER_SIGN (-1.0f)          /* tilting right gives negative roll (as in the ring track) */
#define LINE_OK   9.0f              /* |offset| inside this is "on the line" */
#define EDGE      21.0f             /* |offset| beyond this hits the apron / rail */
#define BEND_MIN  6.0f              /* the rail / apron never slow you below this */
#define NRIVAL    3
#define RIVAL_TAU 7.0f              /* rivals' build-up time constant, s */

typedef enum { PH_READY, PH_RIDE, PH_DONE } phase_t;

static struct {
    phase_t ph;
    float t, race_t;
    float center;       /* roll at the start hold */
    float rel;          /* current tilt relative to it */
    int side;           /* side of the last stroke, 0 = either */
    float last_stroke;  /* race time of the last stroke, < 0 none yet */
    bool clicked;       /* metronome tick played for this stroke */
    float pull, pull_rate;
    int combo, best_combo, perfects, strokes;
    float crank, crank_to;   /* crank angle for the pedal icon (rad) */
    float s;            /* distance along the racing line, px (from the finish line) */
    float v, vmax;      /* m/s */
    float top_flash;
    bool top_said;
    float off, off_v;   /* sideways offset from the racing line (+ = outward), px */
    float gust;
    int lap;
    bool bend;
    float rumble_t, rumble_snd;
    float fin;
    int edge_hits;
    bool on_edge;
    struct { float T, vm, d, fin, lane; uint16_t col; } rv[NRIVAL];
    const char *msg;
    float msg_t;
    uint16_t msg_col;
    const char *rate;   /* last stroke rating */
    float rate_t;
    uint16_t rate_col;
} C;

static void msg(const char *m, uint16_t c, float t)
{
    C.msg = m;
    C.msg_col = c;
    C.msg_t = t;
}

static void rate(const char *m, uint16_t c)
{
    C.rate = m;
    C.rate_col = c;
    C.rate_t = 0.7f;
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

static inline float speed_frac(void)
{
    return arena_clampf(C.v / VTOP, 0.0f, 1.0f);
}

/** Ideal time between strokes: long heavy strokes from standstill, quick ones at speed. */
static inline float ideal_interval(void)
{
    return 1.25f - 0.8f * speed_frac();
}

static void start(void)
{
    memset(&C, 0, sizeof(C));
    C.fin = -1.0f;
    C.last_stroke = -1.0f;
    static const float T0[NRIVAL] = {56.0f, 60.0f, 66.0f};
    float T[NRIVAL];
    arena_rival_times(EV_CYCLE, T0, T);
    const uint16_t col[NRIVAL] = {RGB(229, 57, 53), RGB(60, 140, 255), RGB(200, 90, 240)};
    const float lane[NRIVAL] = {-14.0f, 6.0f, 15.0f};
    for (int i = 0; i < NRIVAL; i++) {
        C.rv[i].T = T[i] * (1.0f + (arena_frand() - 0.5f) * 0.03f);
        const float tau = RIVAL_TAU;
        C.rv[i].vm = DIST / (C.rv[i].T - tau * (1.0f - expf(-C.rv[i].T / tau)));
        C.rv[i].fin = -1.0f;
        C.rv[i].col = col[i];
        if (arena_rival_nation(i) < g_country_count) {
            C.rv[i].col = g_countries[arena_rival_nation(i)].main;   /* national jersey */
        }
        C.rv[i].lane = lane[i];
    }
    if (ghost_active()) {
        C.rv[0].col = GHOST_COL;   /* rival 0 replays the ghost */
    }
    msg("HOLD STILL", C_WHITE, 99.0f);
}

/* ---------- pedalling ---------- */

static const float s_combo_notes[COMBO_MAX] = {
    523.3f, 587.3f, 659.3f, 698.5f, 784.0f, 880.0f, 987.8f, 1046.5f, 1174.7f, 1318.5f,
};

static void pedal_stroke(int side)
{
    const float s = speed_frac();
    const int pull_ms = (int)(600 - 450 * s);   /* heavy and long at low speed */
    float pw;

    C.strokes++;
    if (C.last_stroke < 0.0f || C.race_t - C.last_stroke > 2.6f) {
        pw = 1.0f;                               /* first push from standing */
        rate("PUSH!", C_WHITE);
        board_haptic_pull(pull_ms, 1.0f);
    } else {
        const float r = (C.race_t - C.last_stroke) / ideal_interval();
        if (r < 0.6f) {
            pw = 0.4f * r;
            C.combo = 0;
            rate("TOO FAST", C_ORANGE);
            board_haptic_pull(pull_ms / 4, 0.3f);
        } else if (r < 0.8f) {
            pw = 0.75f * r;
            rate("GOOD", C_LBLUE);
            board_haptic_pull(pull_ms * 3 / 4, 0.7f);
        } else if (r <= 1.3f) {
            pw = 1.0f;
            C.combo = C.combo < COMBO_MAX ? C.combo + 1 : COMBO_MAX;
            C.perfects++;
            if (C.combo > C.best_combo) {
                C.best_combo = C.combo;
            }
            rate("PERFECT", C_GREEN);
            board_haptic_pull(pull_ms, 1.0f);
            const float n = s_combo_notes[C.combo - 1];
            audio_tone(n, n * 1.03f, 90, 0.32f);
        } else if (r <= 2.0f) {
            pw = 0.75f;
            rate("GOOD", C_LBLUE);
            board_haptic_pull(pull_ms * 3 / 4, 0.8f);
        } else {
            pw = 0.4f;
            C.combo = 0;
            rate("TOO SLOW", C_ORANGE);
            board_haptic_pull(pull_ms, 0.6f);
        }
    }
    const float eff = (0.3f + 0.7f * s) * fmaxf(0.0f, 1.0f - powf(C.v / VCAP, 3.0f));
    C.pull += K_PEDAL * pw * eff * (1.0f + 0.02f * C.combo);
    C.pull_rate = C.pull / (0.5f - 0.3f * s);
    audio_play_pitch(SND_CLACK, 0.3f + 0.2f * pw, 0.75f + 0.4f * s);   /* chain / gear click */
    C.last_stroke = C.race_t;
    C.clicked = false;
    C.side = side;
    C.crank_to += 3.14159f;                      /* half a crank turn per stroke */
}

static void pedal_update(float dt)
{
    C.rel = motion_roll() - C.center;
    int s = 0;
    if (C.rel < -PEDAL_TH && C.side != -1) {
        s = -1;
    } else if (C.rel > PEDAL_TH && C.side != 1) {
        s = 1;
    }
    if (s) {
        pedal_stroke(s);
    }
    /* quiet metronome tick when the ideal moment for the next stroke arrives */
    if (C.last_stroke >= 0.0f && !C.clicked && C.race_t - C.last_stroke >= ideal_interval()) {
        C.clicked = true;
        audio_tone(2400.0f, 2400.0f, 8, 0.10f);
    }
    /* combo fades if you stop pedalling */
    if (C.last_stroke >= 0.0f && C.race_t - C.last_stroke > 2.0f * ideal_interval() + 0.3f) {
        C.combo = 0;
    }
}

/* ---------- bends ---------- */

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
    if (C.rate_t > 0.0f) {
        C.rate_t -= dt;
    }
    if (C.top_flash > 0.0f) {
        C.top_flash -= dt;
    }
    C.crank += (C.crank_to - C.crank) * fminf(1.0f, dt * 10.0f);

    switch (C.ph) {
    case PH_READY:
        if (C.t > 1.2f && C.t - dt <= 1.2f) {
            C.center = motion_roll();
            msg("READY...", C_WHITE, 99.0f);
            audio_tone(700.0f, 700.0f, 120, 0.5f);
        }
        if (C.t > 2.2f) {
            C.ph = PH_RIDE;
            C.t = 0.0f;
            msg("GO! SLOW HEAVY STROKES", C_GREEN, 1.6f);
            audio_play(SND_BANG, 0.9f);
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
                C.side = 0;                                   /* either side starts the stroke */
                C.last_stroke = C.race_t - ideal_interval();  /* first stroke out of the bend is on time */
                C.clicked = true;
            }
        }

        if (!bend) {
            pedal_update(dt);
            C.off *= expf(-dt * 1.2f);                         /* straighten up */
        } else {
            /* coast; steer with a held tilt; the combo survives the bend */
            const float steer = arena_clampf(STEER_SIGN * (motion_roll() - C.center) / STEER_MAX, -1.0f, 1.0f);
            C.gust += (-C.gust * 1.5f + (arena_frand() - 0.5f) * 220.0f) * dt;
            const float drift = DRIFT_K * C.v * C.v / R_M;        /* outward */
            C.off_v = drift - STEER_K * steer + C.gust;
            C.off += C.off_v * dt;
            bend_feedback(dt);
        }

        /* the stroke's push, then rolling + air drag */
        if (C.pull > 0.0f) {
            const float a = fminf(C.pull_rate * dt, C.pull);
            C.v += a;
            C.pull -= a;
        }
        C.v -= (DRAG_L * C.v + DRAG_Q * C.v * C.v) * dt;
        C.v = fmaxf(0.0f, C.v);

        /* apron (inside) / rail (outside): a knock and a scrape, but you keep rolling */
        if (fabsf(C.off) > EDGE) {
            const bool outside = C.off > 0.0f;
            C.off = outside ? EDGE - 3.0f : -EDGE + 3.0f;   /* bounced back onto the boards */
            if (!C.on_edge) {
                C.on_edge = true;
                C.edge_hits++;
                C.combo = 0;
                if (C.v > BEND_MIN) {
                    C.v = fmaxf(BEND_MIN, C.v * (outside ? 0.82f : 0.88f));
                }
                msg(outside ? "RAIL!" : "APRON!", C_RED, 0.6f);
                static const uint16_t p[] = {70, 40, 70};
                board_haptic_pattern(p, 3, 1.0f);
                audio_play(outside ? SND_SCRAPE : SND_THUD, 0.6f);
            } else if (C.v > BEND_MIN) {
                C.v = fmaxf(BEND_MIN, C.v * expf(-dt * 0.35f));
            }
        } else if (fabsf(C.off) < EDGE - 6.0f) {
            C.on_edge = false;
        }

        arena_rumble(&C.rumble_snd, C.v / VTOP, dt);
        if (C.v > C.vmax) {
            C.vmax = C.v;
        }
        if (C.v >= 0.95f * VTOP) {
            if (!C.top_said) {
                C.top_said = true;
                C.top_flash = 1.0f;
                msg("TOP SPEED!", C_GOLD, 1.0f);
                audio_tone(988.0f, 1976.0f, 180, 0.45f);
            }
        } else if (C.v < 0.85f * VTOP) {
            C.top_said = false;
        }

        /* the inside line is shorter: progress along the racing line scales with R / (R + off) */
        const float k = bend ? OV_R / (OV_R + C.off) : 1.0f;
        C.s += C.v * M2PX * k * dt;

        const int lap = (int)(my_dist() / LAP_M);
        if (lap > C.lap) {
            C.lap = lap;
            if (C.lap == LAPS - 1) {
                msg("LAST LAP!", C_GOLD, 1.0f);
                audio_play(SND_BELL, 0.7f);
            } else if (C.lap < LAPS) {
                static char buf[16];
                snprintf(buf, sizeof(buf), "LAP %d", C.lap + 1);
                msg(buf, C_CYAN, 0.8f);
                audio_tone(880.0f, 1175.0f, 100, 0.4f);
            }
        }
        ghost_rec(C.race_t, my_dist());
        if (my_dist() >= DIST) {
            C.fin = C.race_t;
            rewind_mark_finish();
            C.ph = PH_DONE;
            C.t = 0.0f;
            audio_play(SND_HORN, 0.45f);
            board_vibrate(250);
            static char buf[16];
            snprintf(buf, sizeof(buf), "%.2f S", C.fin);
            msg(buf, C_YELLOW, 99.0f);
            ESP_LOGI(TAG, "finish %.2f s, top %.1f km/h, %d/%d perfect, best combo %d, edge hits %d",
                     C.fin, C.vmax * 3.6f, C.perfects, C.strokes, C.best_combo, C.edge_hits);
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
            const ghost_t *g = i == 0 ? ghost_active() : NULL;
            if (g) {
                C.rv[i].d = ghost_dist(g, C.race_t);
                if (C.rv[i].fin < 0.0f && C.race_t >= g->fin) {
                    C.rv[i].fin = g->fin;
                }
            } else if (C.rv[i].fin < 0.0f) {
                const float tt = C.race_t, tau = RIVAL_TAU;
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

/* side-view chainring + cranks: turns half a revolution per stroke */
static void draw_crank(float cx, float cy)
{
    gfx_fill_circle(cx, cy, 17.0f, C_DARK);
    gfx_ring_alpha(cx, cy, 13.0f, 3.0f, RGB(200, 200, 210), 255);
    for (int i = 0; i < 2; i++) {
        const float a = C.crank + i * 3.14159f;
        const float ex = cx + sinf(a) * 14.0f, ey = cy - cosf(a) * 14.0f;
        gfx_line(cx, cy, ex, ey, 3.0f, C_WHITE);
        gfx_fill_rect((int)ex - 4, (int)ey - 1, 8, 3, (i == 0) == (C.side <= 0) ? C_GREEN : C_GREY);
    }
    gfx_fill_circle(cx, cy, 3.0f, C_WHITE);
}

/* rhythm bar: the cursor runs from the last stroke; tilt when it's in the green */
static void draw_rhythm(int x, int y, int w)
{
    const float span = 2.2f;
    const int h = 10;
    gfx_fill_rect(x - 2, y - 2, w + 4, h + 4, C_DARK);
    const struct { float a, b; uint16_t c; } z[] = {
        {0.0f, 0.6f, RGB(120, 50, 30)}, {0.6f, 0.8f, RGB(40, 90, 150)}, {0.8f, 1.3f, RGB(40, 170, 70)},
        {1.3f, 2.0f, RGB(40, 90, 150)}, {2.0f, 2.2f, RGB(120, 50, 30)},
    };
    for (size_t i = 0; i < sizeof(z) / sizeof(z[0]); i++) {
        const int x0 = x + (int)(z[i].a / span * w), x1 = x + (int)(z[i].b / span * w);
        gfx_fill_rect(x0, y, x1 - x0, h, z[i].c);
    }
    if (C.last_stroke >= 0.0f) {
        const float r = arena_clampf((C.race_t - C.last_stroke) / ideal_interval(), 0.0f, span);
        const int cx = x + (int)(r / span * w);
        gfx_fill_rect(cx - 2, y - 4, 4, h + 8, C_WHITE);
    }
    /* which way to tilt next */
    const int next = -C.side;
    gfx_text(x - 22, y - 2, "L", 2, next <= 0 ? C_WHITE : C_GREY);
    gfx_text(x + w + 8, y - 2, "R", 2, next >= 0 ? C_WHITE : C_GREY);
}

/* speedometer: segmented bar, gold zone = top speed */
static void draw_speedo(int x, int y, int w)
{
    const int nseg = 20, gap = 2, sw = (w - (nseg - 1) * gap) / nseg;
    const float f = C.v / VTOP;
    for (int i = 0; i < nseg; i++) {
        const float lo = (float)i / nseg;
        uint16_t c;
        if (lo >= 0.95f - 0.001f) {
            c = C_GOLD;
        } else if (lo >= 0.7f) {
            c = C_YELLOW;
        } else {
            c = C_GREEN;
        }
        const bool lit = f > lo;
        const bool blink = C.top_flash > 0.0f && ((int)(C.top_flash * 10.0f) & 1);
        gfx_fill_rect(x + i * (sw + gap), y, sw, 10, lit && !blink ? c : RGB(30, 40, 50));
    }
    /* best speed so far: a small white tick */
    const int mx = x + (int)(arena_clampf(C.vmax / VTOP, 0.0f, 1.0f) * w);
    gfx_fill_rect(mx - 1, y - 3, 2, 16, C_WHITE);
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
    if (ghost_active()) {
        float gx, gy, ghx, ghy;
        oval_at(C.rv[0].d * M2PX, C.rv[0].lane, &gx, &gy, &ghx, &ghy, NULL);
        if (arena_rows((int)gy - 34, (int)gy - 20)) {
            gfx_text_c((int)gx, (int)gy - 38, ghost_label(), 2, GHOST_COL);
        }
    }
    if (C.ph != PH_READY || C.t > 0.3f) {
        draw_rider(C.s, C.off, C_YELLOW, C.crank, true);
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
        if (C.combo >= 2) {
            snprintf(buf, sizeof(buf), "COMBO X%d", C.combo);
            gfx_text(16, 72, buf, 2, C.combo >= COMBO_MAX ? C_GOLD : C_GREEN);
        }
        snprintf(buf, sizeof(buf), "MAX %d KM/H", (int)(C.vmax * 3.6f));
        gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 72, buf, 2, C_WHITE);
    }

    /* infield dashboard: rating, crank + speed, speedometer, rhythm / steering */
    const int iy = (int)(OV_CY - OV_R + OV_HW);   /* infield top, ~223 */
    if (arena_rows(iy, iy + 115)) {
        if (C.rate && C.rate_t > 0.0f && !C.bend) {
            gfx_text_c((int)OV_CX, iy + 6, C.rate, 2, C.rate_col);
        } else if (C.msg && C.msg_t > 0.0f) {
            gfx_text_c((int)OV_CX, iy + 6, C.msg, 2, C.msg_col);
        }
        if (C.ph != PH_READY) {
            draw_crank(OV_CX - 92.0f, (float)iy + 44.0f);
            snprintf(buf, sizeof(buf), "%d", (int)(C.v * 3.6f));
            const uint16_t sc = C.v >= 0.95f * VTOP ? C_GOLD : C_WHITE;
            gfx_text_c((int)OV_CX - 8, iy + 30, buf, 4, sc);
            gfx_text((int)OV_CX + 44, iy + 46, "KM/H", 2, sc);
            draw_speedo((int)OV_CX - 66, iy + 70, 156);
        }
        if (C.ph == PH_RIDE) {
            if (C.bend) {
                /* where you are across the track: centre = racing line */
                const int x0 = (int)OV_CX - 80, w = 160, y = iy + 90;
                gfx_fill_rect(x0, y, w, 10, C_DARK);
                gfx_fill_rect(x0 + w / 2 - (int)(LINE_OK / EDGE * w / 2), y + 2,
                              (int)(LINE_OK / EDGE * w), 6, RGB(40, 120, 60));
                const int mx = x0 + w / 2 + (int)(arena_clampf(C.off / EDGE, -1.0f, 1.0f) * (w / 2 - 3));
                gfx_fill_rect(mx - 3, y - 2, 6, 14, fabsf(C.off) < LINE_OK ? C_GREEN : C_RED);
                gfx_text(x0 - 26, y - 2, "IN", 2, C_WHITE);
                gfx_text(x0 + w + 6, y - 2, "OUT", 2, C_WHITE);
            } else {
                draw_rhythm((int)OV_CX - 80, iy + 90, 160);
            }
        }
    }
    if (C.ph == PH_DONE && C.msg && C.msg_t > 0.0f && arena_rows(iy + 24, iy + 60)) {
        gfx_fill_rect((int)OV_CX - 100, iy + 26, 200, 30, C_GRASS_D);
        gfx_text_c((int)OV_CX, iy + 28, C.msg, 3, C.msg_col);
    }
}

static float result(void)
{
    return C.fin;
}


/* photo finish: seconds between you and the nearest rival at the line */
static float gap(void)
{
    if (C.fin < 0.0f) {
        return -1.0f;
    }
    float g = -1.0f;
    for (int i = 0; i < NRIVAL; i++) {
        if (C.rv[i].fin >= 0.0f && (g < 0.0f || fabsf(C.rv[i].fin - C.fin) < g)) {
            g = fabsf(C.rv[i].fin - C.fin);
        }
    }
    return g;
}

static int place(void)
{
    if (C.fin < 0.0f) {
        return NRIVAL + 1;
    }
    int p = 1;
    for (int i = 0; i < NRIVAL; i++) {
        if (C.rv[i].fin >= 0.0f && C.rv[i].fin < C.fin) {
            p++;
        }
    }
    return p;
}

static void recal(void)
{
    C.center = motion_roll();
}

const event_def_t ev_cycle = {
    .recal = recal,
    .key = "cycle", .rules = 1,
    .state = &C, .state_size = sizeof(C), .replay_secs = 6.0f,
    .name = "CYCLING 750 M",
    .how = {"STRAIGHTS: TILT L/R = PEDAL", "START SLOW, KEEP THE RHYTHM", "BENDS: HOLD A TILT TO STEER", "3 LAPS - STAY ON THE LINE"},
    .lower_better = true,
    .unit = "S",
    .pts_zero = 130.0f,
    .pts_ref = 60.0f,
    .start = start,
    .update = update,
    .render = render,
    .result = result,
    .place = place,
    .gap = gap,
};
