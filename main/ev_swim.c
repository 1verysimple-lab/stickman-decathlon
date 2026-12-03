/*
 * Event 5: SWIMMING 200 M: a 50 m pool seen from above, four lanes, four lengths.
 *
 *  - The start: hold still on the block, then on the beep PUSH the board hard.
 *    A quick, strong push = a long dive and a fast entry (you glide on it).
 *    Pushing before the beep is a false start (the second one disqualifies).
 *  - Swimming: tilt left / right in rhythm, kayak style. Cadence is speed,
 *    a steady rhythm adds a bit more.
 *  - Energy: stroking faster than a cruise rhythm drains it, easing off lets
 *    it come back. Below a quarter you fade, so pace the 200 m.
 *  - Turns: coming into each wall, TAP the screen (from 3 m out until you've
 *    flipped) for a PERFECT TURN and a strong push-off; miss it and it's an
 *    average turn.
 * Three CPU swimmers in the other lanes; with a ghost, lane 2 swims its run.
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
#include "rewind.h"
#include "arena.h"
#include "ghost.h"
#include "trophies.h"
#include "countries.h"

static const char *TAG = "swim";

/* ---------- tuning ---------- */
#define POOL_M      50.0f
#define LENGTHS     4
#define DIST        (POOL_M * LENGTHS)
#define VTOP        6.0f        /* m/s at full rhythm ("movie" swimming: ~36 s for 200 m) */
#define CAD_CRUISE  2.3f        /* strokes/s you can hold forever */
#define DRAIN_BASE  0.012f      /* energy per second while swimming */
#define DRAIN_K     0.045f      /* extra per second per stroke/s above cruise */
#define RECOVER     0.035f      /* per second when easing off below 2.0 strokes/s */
#define TIRED_AT    0.25f       /* below this you fade */
#define START_G     1.5f        /* a push off the block (calm hands ~0.1 g) */
#define FALSE_G     1.4f        /* moving this hard before the beep = false start */
#define TURN_T      0.6f        /* time at the wall for the flip */
#define TURN_WIN_M  3.0f        /* the tap window opens this far from the wall */
#define V_PERFECT   4.8f        /* push-off speed after a perfect turn */
#define V_AVERAGE   3.0f        /* ... after an average one */
#define FLIGHT_T    0.5f        /* dive: time in the air */

/* ---------- layout ---------- */
#define POOL_X0     34.0f
#define POOL_X1     450.0f
#define PPM         ((POOL_X1 - POOL_X0) / POOL_M)
#define POOL_Y0     104
#define LANE_H      76
#define NLANE       4
#define ME_LANE     2
#define NRIVAL      3
#define GHOST_RV    1           /* the rival in lane 2 swims the ghost */

typedef enum { PH_BLOCK, PH_MARKS, PH_GO, PH_FLIGHT, PH_SWIM, PH_DONE } phase_t;

typedef struct {
    float d, v;                 /* distance swum (m, 0..200), speed */
    float fin;                  /* finish time, -1 = still swimming */
    float react;                /* rivals: time on the block after the beep */
    float T;                    /* rivals: target time */
    float stroke;               /* arm phase */
    uint16_t cap;
    int lane;
} swimmer_t;

static struct {
    phase_t ph;
    float t, race_t;
    float beep_at;              /* PH_MARKS: when the beep goes */
    int false_starts;
    bool dq;
    swimmer_t me, rv[NRIVAL];
    tiltrun_t tr;
    float energy;
    float push_peak;            /* start push: peak g */
    float react;                /* your reaction to the beep */
    float dive_m;               /* where you hit the water */
    int length;                 /* 0..3 */
    float turn_t;               /* >0: flipping at the wall */
    bool turn_tapped;           /* tapped in the window for this wall */
    bool turn_cued;             /* "TAP!" given for this wall */
    int good_turns;
    float tired_cue;
    float splash_t;             /* entry splash animation */
    float splash_x;
    const char *msg;
    float msg_t;
    uint16_t msg_col;
} W;

static void msg(const char *m, uint16_t c, float t)
{
    W.msg = m;
    W.msg_col = c;
    W.msg_t = t;
}

/* screen x of a distance: there and back along the pool */
static float x_of(float d, int *dir_out)
{
    const int len = (int)(fminf(d, DIST - 0.001f) / POOL_M);
    const float in = d - len * POOL_M;
    const int dir = (len & 1) ? -1 : 1;
    if (dir_out) {
        *dir_out = dir;
    }
    return POOL_X0 + (dir > 0 ? in : POOL_M - in) * PPM;
}

static inline float lane_y(int lane)
{
    return POOL_Y0 + LANE_H * lane + LANE_H * 0.5f;
}

/* rivals: quick dive, then an even pace (ends on time T) */
static float rival_d(const swimmer_t *r, float t)
{
    const float tt = t - r->react;
    if (tt <= 0.0f) {
        return 0.0f;
    }
    const float tau = 1.3f, T = r->T - r->react;
    const float vm = DIST / (T - tau * (1.0f - expf(-T / tau)));
    return vm * (tt - tau * (1.0f - expf(-tt / tau)));
}

static void to_block(void)
{
    W.ph = PH_BLOCK;
    W.t = 0.0f;
    W.race_t = 0.0f;
    memset(&W.me, 0, sizeof(W.me));
    W.me.fin = -1.0f;
    W.me.lane = ME_LANE;
    W.me.cap = stick_player_body();
    W.energy = 1.0f;
    W.length = 0;
    W.turn_t = 0.0f;
    W.react = -1.0f;
    W.dive_m = 0.0f;
    msg("HOLD STILL", C_WHITE, 99.0f);
}

static void start(void)
{
    memset(&W, 0, sizeof(W));
    static const float T0[NRIVAL] = {48.0f, 54.0f, 60.0f};   /* beginner field */
    float T[NRIVAL];
    arena_rival_times(EV_SWIM, T0, T);
    const uint16_t caps[NRIVAL] = {RGB(229, 57, 53), RGB(70, 200, 110), RGB(200, 90, 240)};
    const int lanes[NRIVAL] = {0, 1, 3};
    for (int i = 0; i < NRIVAL; i++) {
        swimmer_t *r = &W.rv[i];
        r->T = T[i] * (1.0f + (arena_frand() - 0.5f) * 0.03f);
        r->react = 0.55f + arena_frand() * 0.25f;
        r->fin = -1.0f;
        r->cap = caps[i];
        if (arena_rival_nation(i) < g_country_count) {
            r->cap = g_countries[arena_rival_nation(i)].main;   /* national cap */
        }
        r->lane = lanes[i];
        r->stroke = arena_frand() * 6.28f;
    }
    if (ghost_active()) {
        W.rv[GHOST_RV].cap = GHOST_COL;
    }
    to_block();
    audio_set_water_level(0.15f);
}

/* ---------- the race ---------- */

static void finish_me(void)
{
    W.me.fin = W.race_t;
    rewind_mark_finish();
    W.ph = PH_DONE;
    W.t = 0.0f;
    audio_play(SND_HORN, 0.45f);
    board_vibrate(250);
    static char buf[16];
    snprintf(buf, sizeof(buf), "%.2f S", W.me.fin);
    msg(buf, C_YELLOW, 99.0f);
    ESP_LOGI(TAG, "finish %.2f s (reaction %.2f, dive %.1f m, good turns %d, energy left %.0f%%)", W.me.fin,
             W.react, W.dive_m, W.good_turns, W.energy * 100.0f);
}

static void update_rivals(float dt)
{
    const bool racing = W.ph >= PH_GO && !W.dq;
    for (int i = 0; i < NRIVAL; i++) {
        swimmer_t *r = &W.rv[i];
        const ghost_t *g = i == GHOST_RV ? ghost_active() : NULL;
        const float prev = r->d;
        if (!racing) {
            r->d = 0.0f;
        } else if (g) {
            r->d = fminf(ghost_dist(g, W.race_t), DIST);
            if (r->fin < 0.0f && W.race_t >= g->fin) {
                r->fin = g->fin;
            }
        } else if (r->fin < 0.0f) {
            r->d = rival_d(r, W.race_t);
            if (r->d >= DIST) {
                r->d = DIST;
                r->fin = W.race_t;
            }
        }
        r->v = dt > 0.0f ? (r->d - prev) / dt : 0.0f;
        r->stroke += dt * (2.0f + r->v * 0.9f);
    }
}

static bool update(float dt, const ev_input_t *in)
{
    W.t += dt;
    if (W.msg_t > 0.0f && W.msg_t < 90.0f) {
        W.msg_t -= dt;
    }
    float dyn, up;
    motion_take_peaks(&dyn, &up);

    switch (W.ph) {
    case PH_BLOCK:
        if (W.t > 1.2f) {
            tiltrun_reset(&W.tr);   /* this hold is "level" for the strokes */
            W.ph = PH_MARKS;
            W.t = 0.0f;
            W.beep_at = 1.2f + arena_frand() * 1.0f;
            msg("TAKE YOUR MARKS", C_WHITE, 99.0f);
            audio_play(SND_WHISTLE, 0.4f);
        }
        break;

    case PH_MARKS:
        if (W.t > 0.25f && dyn > FALSE_G) {
            W.false_starts++;
            audio_play(SND_WHISTLE, 0.8f);
            board_vibrate(300);
            if (W.false_starts >= 2) {
                W.dq = true;
                W.ph = PH_DONE;
                W.t = 0.0f;
                msg("DISQUALIFIED", C_RED, 99.0f);
                audio_play(SND_OOH, 0.6f);
            } else {
                to_block();
                msg("FALSE START!", C_RED, 1.5f);
            }
            break;
        }
        if (W.t >= W.beep_at) {
            W.ph = PH_GO;
            W.t = 0.0f;
            W.race_t = 0.0f;
            audio_play(SND_BANG, 0.9f);
            cue(CUE_FLICK);
            msg("PUSH!", C_GREEN, 1.0f);
        }
        break;

    case PH_GO:
        /* waiting on the block for your push (the clock is running) */
        W.race_t += dt;
        if (dyn > START_G || W.t > 1.6f) {
            W.react = W.t;
            W.push_peak = dyn > START_G ? dyn : 0.0f;
            /* strong + quick = a long dive and a fast entry */
            const float q = arena_clampf((W.push_peak - START_G) / 2.5f, 0.0f, 1.0f);
            const float quick = arena_clampf(1.0f - (W.react - 0.15f) / 0.6f, 0.0f, 1.0f);
            const float k = W.push_peak > 0.0f ? 0.7f * q + 0.3f * quick : 0.0f;
            W.dive_m = 2.5f + 3.5f * k;
            W.me.v = 2.6f + 3.2f * k;
            W.ph = PH_FLIGHT;
            W.t = 0.0f;
            audio_play(SND_WHOOSH, 0.5f + 0.4f * k);
            msg(k > 0.75f ? "GREAT START!" : k > 0.4f ? "GOOD START" : "SLOW START",
                k > 0.75f ? C_GOLD : k > 0.4f ? C_GREEN : C_ORANGE, 1.2f);
        }
        break;

    case PH_FLIGHT:
        W.race_t += dt;
        W.me.d = W.dive_m * fminf(1.0f, W.t / FLIGHT_T);
        ghost_rec(W.race_t, W.me.d);
        if (W.t >= FLIGHT_T) {
            W.ph = PH_SWIM;
            W.t = 0.0f;
            W.splash_t = 0.6f;
            W.splash_x = x_of(W.me.d, NULL);
            audio_play_pitch(SND_SPLASH_BIG, 0.7f, 1.1f);
            board_vibrate(120);
            W.tr.side = 0;   /* either arm first */
        }
        break;

    case PH_SWIM: {
        W.race_t += dt;
        const float fade = W.energy >= TIRED_AT ? 1.0f : 0.55f + 0.45f * W.energy / TIRED_AT;
        /* the turn window: from 3 m before the wall until the flip is done */
        const bool tapped = in->tap || in->btn_ai || in->btn_boot;
        const float to_wall = POOL_M * (W.length + 1) - W.me.d;
        const bool window = W.turn_t > 0.0f || (W.length < LENGTHS - 1 && to_wall <= TURN_WIN_M);
        if (window && !W.turn_cued) {
            W.turn_cued = true;
            cue(CUE_TAP);
            msg("TAP!", C_CYAN, 0.7f);
        }
        if (window && tapped && !W.turn_tapped) {
            W.turn_tapped = true;
            audio_tone(900.0f, 1300.0f, 60, 0.35f);
        }
        if (W.turn_t > 0.0f) {
            /* flipping at the wall */
            W.turn_t -= dt;
            if (W.turn_t <= 0.0f) {
                if (W.turn_tapped) {
                    W.me.v = V_PERFECT;
                    W.good_turns++;
                    trophy_note(NOTE_PERFECT_TURN);
                    msg("PERFECT TURN!", C_GOLD, 0.9f);
                    audio_tone(700.0f, 1100.0f, 90, 0.4f);
                    board_vibrate(60);
                } else {
                    W.me.v = V_AVERAGE;
                    msg("TURN", C_WHITE, 0.6f);
                }
                W.turn_tapped = false;
                W.turn_cued = false;
            }
            W.tr.t += dt;   /* strokes don't count mid-flip */
        } else {
            const uint32_t s0 = W.tr.strides;
            W.me.v = tiltrun_update(&W.tr, W.me.v, VTOP * fade, dt);
            if (W.tr.strides != s0) {
                audio_play_pitch(SND_STROKE, 0.35f, 0.9f + arena_frand() * 0.2f);
            }
        }
        /* energy: hard strokes drain it, an easy rhythm lets it come back */
        const float cad = W.tr.cad;
        W.energy -= dt * (DRAIN_BASE + DRAIN_K * fmaxf(0.0f, cad - CAD_CRUISE));
        if (cad < 2.0f) {
            W.energy += dt * RECOVER;
        }
        W.energy = arena_clampf(W.energy, 0.0f, 1.0f);
        if (W.energy < TIRED_AT) {
            W.tired_cue -= dt;
            if (W.tired_cue <= 0.0f) {
                cue(CUE_HEARTBEAT);
                W.tired_cue = 1.2f;
                if (W.msg_t <= 0.0f) {
                    msg("TIRED - EASE OFF!", C_ORANGE, 1.0f);
                }
            }
        }
        W.me.d += W.me.v * dt;
        W.me.stroke += dt * (2.0f + W.me.v * 0.9f);
        audio_set_water_level(0.15f + 0.35f * arena_clampf(W.me.v / VTOP, 0.0f, 1.0f));
        /* the wall: flip and push */
        const int len = (int)(W.me.d / POOL_M);
        if (len > W.length && len < LENGTHS) {
            W.length = len;
            W.turn_t = TURN_T;
            W.me.v *= 0.4f;
            if (W.length == LENGTHS - 1) {
                audio_play(SND_BELL, 0.7f);
                msg("LAST LENGTH!", C_GOLD, 1.0f);
            }
        }
        ghost_rec(W.race_t, W.me.d);
        if (W.me.d >= DIST) {
            W.me.d = DIST;
            finish_me();
        }
        break;
    }

    case PH_DONE:
        if (!W.dq) {
            W.race_t += dt;   /* the others swim in */
        }
        W.me.v *= expf(-dt * 2.0f);
        if ((W.t > 1.0f && (in->tap || in->btn_ai || in->btn_boot)) || W.t > 4.5f) {
            audio_set_water_level(0.0f);
            return true;
        }
        break;
    }
    if (W.splash_t > 0.0f) {
        W.splash_t -= dt;
    }
    update_rivals(dt);
    return false;
}

/* ---------- drawing ---------- */

static void draw_pool(void)
{
    if (!arena_rows(POOL_Y0 - 14, POOL_Y0 + LANE_H * NLANE + 14)) {
        return;
    }
    gfx_fill_rect(0, POOL_Y0 - 14, LCD_W, LANE_H * NLANE + 28, RGB(205, 210, 216));   /* deck tiles */
    gfx_fill_rect((int)POOL_X0, POOL_Y0, (int)(POOL_X1 - POOL_X0), LANE_H * NLANE, RGB(40, 140, 210));
    for (int s = 0; s < 2; s++) {   /* 15 m marks */
        const int x = (int)(POOL_X0 + (s ? 35.0f : 15.0f) * PPM);
        gfx_fill_rect(x - 1, POOL_Y0, 2, LANE_H * NLANE, RGB(70, 165, 225));
    }
    for (int l = 0; l < NLANE; l++) {
        const int y = (int)lane_y(l);
        /* black line on the bottom, with the T at both ends */
        gfx_fill_rect((int)POOL_X0 + 26, y - 2, (int)(POOL_X1 - POOL_X0) - 52, 4, RGB(25, 85, 140));
        gfx_fill_rect((int)POOL_X0 + 22, y - 9, 4, 18, RGB(25, 85, 140));
        gfx_fill_rect((int)POOL_X1 - 26, y - 9, 4, 18, RGB(25, 85, 140));
        /* starting blocks */
        gfx_fill_rect(6, y - 12, 24, 24, C_WHITE);
        char n[4];
        snprintf(n, sizeof(n), "%d", l + 1);
        gfx_text_c(18, y - 7, n, 2, C_BLACK);
    }
    /* lane ropes: red near the walls, blue and white in between */
    for (int k = 0; k <= NLANE; k++) {
        const int y = POOL_Y0 + LANE_H * k;
        for (int x = (int)POOL_X0; x < (int)POOL_X1; x += 8) {
            const bool end = x < POOL_X0 + 5 * PPM || x > POOL_X1 - 5 * PPM;
            gfx_fill_rect(x, y - 2, 6, 4, end ? C_RED : (((x / 8) & 1) ? C_WHITE : RGB(40, 90, 230)));
        }
    }
}

/* one swimmer from above: cap, arms windmilling, kicks, a wake */
static void draw_swimmer(const swimmer_t *s, bool me, bool ghost, bool on_block, bool flying, float fly_k)
{
    const float y = lane_y(s->lane);
    if (!arena_rows((int)y - 40, (int)y + 40)) {
        return;
    }
    if (on_block) {
        gfx_fill_circle(18.0f, y, 8.0f, C_BLACK);
        gfx_fill_circle(18.0f, y, 7.0f, s->cap);
        return;
    }
    int dir = 1;
    const float x = flying ? POOL_X0 + s->d * PPM : x_of(s->d, &dir);
    const uint16_t skin = RGB(240, 200, 160);
    if (flying) {
        const float sc = 1.0f + 0.35f * sinf(fly_k * 3.14159f);   /* closer to us mid-air */
        gfx_fill_circle_alpha(x + 6.0f, y + 10.0f, 10.0f * sc, RGB(20, 80, 140), 120);   /* shadow */
        gfx_line(x - 26.0f * sc, y, x, y, 6.0f * sc, skin);                                /* stretched out */
        gfx_line(x, y - 3, x + 14.0f * sc, y - 2, 3.0f, skin);                             /* arms together */
        gfx_line(x, y + 3, x + 14.0f * sc, y + 2, 3.0f, skin);
        gfx_fill_circle(x, y, 7.5f * sc, s->cap);
        return;
    }
    /* wake */
    const float sp = arena_clampf(s->v / VTOP, 0.0f, 1.0f);
    if (sp > 0.1f) {
        for (int k = 1; k <= 3; k++) {
            gfx_fill_circle_alpha(x - dir * (16.0f + k * 9.0f), y + ((k & 1) ? 3.0f : -3.0f), 3.0f + k,
                                  C_WHITE, (uint8_t)(sp * (110 - k * 25)));
        }
    }
    if (!ghost) {
        /* body + kicking feet */
        gfx_line(x - dir * 22.0f, y, x, y, 6.0f, RGB(220, 175, 140));
        const float kick = sinf(s->stroke * 3.0f) * 3.0f;
        gfx_line(x - dir * 22.0f, y, x - dir * 30.0f, y - 3 + kick, 3.0f, RGB(220, 175, 140));
        gfx_line(x - dir * 22.0f, y, x - dir * 30.0f, y + 3 - kick, 3.0f, RGB(220, 175, 140));
    }
    /* arms: one reaching forward while the other pulls back */
    for (int side = -1; side <= 1; side += 2) {
        const float k = sinf(s->stroke + (side > 0 ? 3.14159f : 0.0f));
        const float ex = x + dir * k * 15.0f, ey = y + side * (9.0f - fabsf(k) * 3.0f);
        if (ghost) {
            gfx_fill_circle_alpha(ex, ey, 3.0f, GHOST_COL, 140);
        } else {
            gfx_line(x, y + side * 5.0f, ex, ey, 3.5f, skin);
            if (k > 0.85f) {
                gfx_fill_circle_alpha(ex + dir * 3.0f, ey, 4.0f, C_WHITE, 160);   /* hand entry */
            }
        }
    }
    if (ghost) {
        gfx_fill_circle_alpha(x, y, 8.5f, GHOST_COL, 150);
        gfx_text_c((int)x, (int)y - 32, ghost_label(), 2, GHOST_COL);
    } else {
        gfx_fill_circle(x, y, 8.0f, C_BLACK);
        gfx_fill_circle(x, y, 7.0f, s->cap);
        if (me) {
            gfx_fill_circle(x + dir * 3.0f, y - 2.0f, 1.6f, C_WHITE);   /* goggles glint */
        }
    }
}

static void render(void)
{
    char buf[32];
    const int bottom = POOL_Y0 + LANE_H * NLANE + 14;
    if (arena_rows(0, POOL_Y0 - 14)) {
        gfx_fill_rect(0, 0, LCD_W, POOL_Y0 - 14, RGB(16, 30, 60));
    }
    if (arena_rows(bottom, LCD_H)) {
        gfx_fill_rect(0, bottom, LCD_W, LCD_H - bottom, RGB(16, 30, 60));
    }
    draw_pool();

    const bool ghosting = ghost_active() != NULL;
    for (int i = 0; i < NRIVAL; i++) {
        const swimmer_t *r = &W.rv[i];
        const bool ghost = i == GHOST_RV && ghosting;
        const float tt = W.race_t - (ghost ? 0.0f : r->react);
        const bool block = W.ph < PH_GO || (W.ph >= PH_GO && tt <= 0.0f && r->d <= 0.0f);
        const bool fly = !ghost && !block && tt < FLIGHT_T && r->d < 6.0f;
        draw_swimmer(r, false, ghost, block && !ghost, fly, fly ? tt / FLIGHT_T : 0.0f);
    }
    draw_swimmer(&W.me, true, false, W.ph <= PH_GO, W.ph == PH_FLIGHT, W.t / FLIGHT_T);
    if (W.splash_t > 0.0f) {
        const float k = 1.0f - W.splash_t / 0.6f;
        gfx_ring_alpha(W.splash_x, lane_y(ME_LANE), 8.0f + 26.0f * k, 3.0f, C_WHITE, (uint8_t)(230 * (1.0f - k)));
    }

    /* HUD */
    if (arena_rows(0, POOL_Y0 - 14)) {
        gfx_text(16, 10, "SWIM 200 M", 2, C_WHITE);
        snprintf(buf, sizeof(buf), "%.2f", W.me.fin >= 0.0f ? W.me.fin : W.race_t);
        gfx_text(16, 34, buf, 4, C_WHITE);
        snprintf(buf, sizeof(buf), "LENGTH %d/%d", W.length + 1, LENGTHS);
        gfx_text(LCD_W - 16 - gfx_text_width(buf, 2), 10, buf, 2, W.length == LENGTHS - 1 ? C_GOLD : C_WHITE);
        /* energy */
        const int ex = 280, ey = 38, ew = 184, eh = 16;
        gfx_text(ex, ey + 4, "ENERGY", 1, C_GREY);
        gfx_fill_rect(ex + 44, ey, ew - 44, eh, C_DARK);
        const uint16_t ec = W.energy < TIRED_AT ? C_RED : W.energy < 0.5f ? C_ORANGE : C_GREEN;
        gfx_fill_rect(ex + 46, ey + 2, (int)((ew - 48) * W.energy), eh - 4, ec);
        /* progress strip: everyone's distance */
        gfx_fill_rect(16, 76, 448, 4, C_DARK);
        for (int i = 0; i < NRIVAL; i++) {
            gfx_fill_circle(16 + 448 * arena_clampf(W.rv[i].d / DIST, 0, 1), 78, 5, W.rv[i].cap);
        }
        gfx_fill_circle(16 + 448 * arena_clampf(W.me.d / DIST, 0, 1), 78, 6, C_YELLOW);
    }
    if (W.ph == PH_SWIM || W.ph == PH_FLIGHT) {
        if (arena_rows(bottom, LCD_H)) {
            tiltrun_meter(&W.tr, 110, 440);
        }
    } else if (W.ph <= PH_GO && arena_rows(bottom, LCD_H)) {
        gfx_text_c(240, 438, W.ph == PH_GO ? "PUSH THE BOARD!" : "PUSH ON THE BEEP", 2, C_CYAN);
    }
    if (W.msg && W.msg_t > 0.0f) {
        gfx_text_c(240, 224, W.msg, W.msg_col == C_YELLOW ? 5 : 3, W.msg_col);
    }
}

static float result(void)
{
    return W.dq ? -1.0f : W.me.fin;
}


/* photo finish: seconds between you and the nearest rival at the line */
static float gap(void)
{
    if (W.me.fin < 0.0f) {
        return -1.0f;
    }
    float g = -1.0f;
    for (int i = 0; i < NRIVAL; i++) {
        if (W.rv[i].fin >= 0.0f && (g < 0.0f || fabsf(W.rv[i].fin - W.me.fin) < g)) {
            g = fabsf(W.rv[i].fin - W.me.fin);
        }
    }
    return g;
}

static int place(void)
{
    if (W.me.fin < 0.0f) {
        return NRIVAL + 1;
    }
    int p = 1;
    for (int i = 0; i < NRIVAL; i++) {
        if (W.rv[i].fin >= 0.0f && W.rv[i].fin < W.me.fin) {
            p++;
        }
    }
    return p;
}

static void recal(void)
{
    W.tr.center = motion_roll();
}

const event_def_t ev_swim = {
    .recal = recal,
    .key = "swim", .rules = 2,   /* 2: pool race with a dive start, rhythm strokes, energy and turns */
    .state = &W, .state_size = sizeof(W), .replay_secs = 6.0f,
    .name = "SWIM 200 M",
    .how = {"PUSH OFF THE BLOCK ON THE BEEP", "TILT L/R IN RHYTHM TO SWIM", "DON'T EMPTY YOUR ENERGY", "TAP AT EACH WALL TO TURN"},
    .lower_better = true,
    .unit = "S",
    .pts_zero = 90.0f,
    .pts_ref = 46.0f,
    .start = start,
    .update = update,
    .render = render,
    .result = result,
    .place = place,
    .gap = gap,
};
