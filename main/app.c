/*
 * Stickman Decathlon — app shell: menus, event flow, scoring, records, settings.
 *
 *   MENU ─┬─ DECATHLON ─> INTRO ─> PLAY ─> RESULT ─> (next event ...) ─> SUMMARY
 *         ├─ EVENTS ────> INTRO ─> PLAY ─> RESULT (retry / menu)
 *         ├─ RECORDS
 *         └─ SETTINGS
 *
 * Events are plug-ins (event.h). Everything here is touch-driven.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "board.h"
#include "gfx.h"
#include "audio.h"
#include "motion.h"
#include "stickman.h"
#include "event.h"
#include "scores.h"
#include "game.h"
#include "arena.h"
#include "app.h"

static const char *TAG = "app";

#define C_BG      RGB(14, 26, 58)
#define C_BG2     RGB(22, 40, 84)
#define C_PANEL   RGB(14, 30, 60)
#define C_DARK    RGB(10, 20, 40)
#define C_TRACK   RGB(196, 84, 60)
#define C_GRASS   RGB(56, 142, 60)
#define C_WHITE   RGB(255, 255, 255)
#define C_BLACK   RGB(0, 0, 0)
#define C_GREY    RGB(110, 120, 140)
#define C_YELLOW  RGB(255, 214, 60)
#define C_GOLD    RGB(255, 200, 40)
#define C_CYAN    RGB(60, 225, 255)
#define C_GREEN   RGB(102, 230, 120)
#define C_RED     RGB(229, 57, 53)
#define C_ORANGE  RGB(255, 140, 0)

typedef enum { SC_MENU, SC_EVENTS, SC_INTRO, SC_PLAY, SC_RESULT, SC_SUMMARY, SC_RECORDS, SC_SETTINGS } scene_t;

static const char *s_ev_names[EV_COUNT] = {
    "100 M DASH", "CYCLING 750M", "SHOT PUT", "SKATEBOARD", "SWIM 200 M",
    "HIGH DIVING", "DISCUS", "JAVELIN", "ARCHERY", "KAYAK 200 M",
};

static struct {
    scene_t sc;
    float t;                 /* time in scene */
    ev_input_t in;
    bool touching, touch_was;
    int ev;                  /* current event */
    /* result of the last event */
    float perf;
    int pts, rank;
    /* decathlon run */
    bool deca;
    int deca_pts[EV_COUNT];
    bool deca_done[EV_COUNT];
    int deca_total, deca_rank;
    bool confirm_reset;
    float jog_x, jog_ph;     /* menu mascot */
} A;

/* ---------- UI helpers ---------- */

typedef struct { int x, y, w, h; } rect_t;

static bool hit(rect_t r)
{
    return A.in.tap && A.in.tx >= r.x && A.in.tx < r.x + r.w && A.in.ty >= r.y && A.in.ty < r.y + r.h;
}

static void button(rect_t r, const char *label, bool on, uint16_t accent)
{
    gfx_fill_rect(r.x, r.y, r.w, r.h, on ? accent : C_DARK);
    gfx_fill_rect(r.x, r.y, r.w, 2, accent);
    gfx_fill_rect(r.x, r.y + r.h - 2, r.w, 2, accent);
    gfx_fill_rect(r.x, r.y, 2, r.h, accent);
    gfx_fill_rect(r.x + r.w - 2, r.y, 2, r.h, accent);
    gfx_text_c(r.x + r.w / 2, r.y + (r.h - 14) / 2, label, 2, on ? C_BLACK : C_WHITE);
}

static void click(void)
{
    board_vibrate(15);
    audio_tone(880.0f, 990.0f, 40, 0.35f);
}

static void go(scene_t sc)
{
    A.sc = sc;
    A.t = 0.0f;
    A.confirm_reset = false;
}

static void background(void)
{
    gfx_fill_rect(0, 0, LCD_W, 380, C_BG);
    gfx_fill_rect(0, 300, LCD_W, 80, C_BG2);
    gfx_fill_rect(0, 380, LCD_W, 60, C_TRACK);
    gfx_fill_rect(0, 398, LCD_W, 2, C_WHITE);
    gfx_fill_rect(0, 420, LCD_W, 2, C_WHITE);
    gfx_fill_rect(0, 440, LCD_W, 40, C_GRASS);
}

static void mascot(void)
{
    stick_pose_t p;
    stick_pose_run(&p, A.jog_ph, 0.35f);
    stick_shadow(A.jog_x, 416, 0.8f);
    stick_draw(A.jog_x, 416, 0.8f, &p, C_YELLOW, C_WHITE);
}

static int first_event(void)
{
    for (int i = 0; i < EV_COUNT; i++) {
        if (g_events[i]) {
            return i;
        }
    }
    return -1;
}

static int next_event(int from)
{
    for (int i = from + 1; i < EV_COUNT; i++) {
        if (g_events[i]) {
            return i;
        }
    }
    return -1;
}

static void format_best(int ev, char *buf, int len)
{
    const score_table_t *t = scores_get(ev);
    if (!g_events[ev]) {
        snprintf(buf, len, "SOON");
    } else if (t->n == 0) {
        snprintf(buf, len, "NO RECORD YET");
    } else {
        event_format(g_events[ev], t->e[0].perf, buf, len);
    }
}

/* ---------- scenes: update ---------- */

static const rect_t R_DECA = {40, 176, 190, 56}, R_EVENTS = {250, 176, 190, 56};
static const rect_t R_RECORDS = {40, 244, 190, 56}, R_SETTINGS = {250, 244, 190, 56};
static const rect_t R_LEFT = {40, 316, 190, 52}, R_RIGHT = {250, 316, 190, 52};

static rect_t event_tile(int i)
{
    return (rect_t){i % 2 ? 246 : 24, 52 + (i / 2) * 50, 210, 46};
}

static void start_event(int ev)
{
    A.ev = ev;
    go(SC_INTRO);
}

static void finish_event(void)
{
    const event_def_t *ev = g_events[A.ev];
    A.perf = ev->result();
    A.pts = event_points(ev, A.perf);
    A.rank = A.perf >= 0.0f ? scores_submit(A.ev, A.perf, A.pts, "YOU") : -1;
    if (A.deca) {
        A.deca_pts[A.ev] = A.pts;
        A.deca_done[A.ev] = true;
    }
    if (A.rank == 0) {
        audio_play(SND_FANFARE, 0.6f);
        audio_play(SND_CHEER, 0.5f);
        board_vibrate(200);
    } else if (A.perf < 0.0f) {
        audio_play(SND_OOH, 0.55f);
    } else if (A.pts >= 850) {
        audio_play(SND_CHEER, 0.45f);
    }
    ESP_LOGI(TAG, "%s: perf %.2f -> %d pts (rank %d)", ev->name, A.perf, A.pts, A.rank);
    go(SC_RESULT);
}

static void update(float dt)
{
    A.t += dt;
    A.jog_ph += dt * 9.0f;
    A.jog_x += dt * 60.0f;
    if (A.jog_x > LCD_W + 40) {
        A.jog_x = -40;
    }

    switch (A.sc) {
    case SC_MENU:
        if (hit(R_DECA)) {
            click();
            memset(A.deca_pts, 0, sizeof(A.deca_pts));
            memset(A.deca_done, 0, sizeof(A.deca_done));
            A.deca = true;
            start_event(first_event());
        } else if (hit(R_EVENTS)) {
            click();
            A.deca = false;
            go(SC_EVENTS);
        } else if (hit(R_RECORDS)) {
            click();
            go(SC_RECORDS);
        } else if (hit(R_SETTINGS)) {
            click();
            go(SC_SETTINGS);
        }
        break;

    case SC_EVENTS:
        for (int i = 0; i < EV_COUNT; i++) {
            if (hit(event_tile(i)) && g_events[i]) {
                click();
                start_event(i);
            }
        }
        if (hit((rect_t){170, 312 + 106, 140, 48}) || A.in.btn_boot) {
            click();
            go(SC_MENU);
        }
        break;

    case SC_INTRO:
        if (hit(R_RIGHT) || A.in.btn_ai) {
            click();
            motion_reset();
            g_events[A.ev]->start();
            go(SC_PLAY);
        } else if (hit(R_LEFT) || A.in.btn_boot) {
            click();
            A.deca = false;
            go(SC_MENU);
        }
        break;

    case SC_PLAY:
        if (g_events[A.ev]->update(dt, &A.in)) {
            finish_event();
        }
        break;

    case SC_RESULT:
        if (A.t < 0.6f) {
            break;
        }
        if (A.deca) {
            if (hit(R_RIGHT) || A.in.btn_ai) {
                click();
                const int nx = next_event(A.ev);
                if (nx >= 0) {
                    start_event(nx);
                } else {
                    A.deca_total = 0;
                    for (int i = 0; i < EV_COUNT; i++) {
                        A.deca_total += A.deca_pts[i];
                    }
                    A.deca_rank = scores_submit(EV_COUNT, (float)A.deca_total, A.deca_total, "YOU");
                    audio_play(SND_HORN, 0.5f);
                    audio_play(SND_CHEER, 0.6f);
                    go(SC_SUMMARY);
                }
            } else if (hit(R_LEFT)) {
                click();
                A.deca = false;
                go(SC_MENU);
            }
        } else {
            if (hit(R_LEFT)) {
                click();
                start_event(A.ev);
            } else if (hit(R_RIGHT) || A.in.btn_boot) {
                click();
                go(SC_EVENTS);
            }
        }
        break;

    case SC_SUMMARY:
        if (A.t > 1.0f && (hit((rect_t){170, 404, 140, 48}) || A.in.btn_boot)) {
            click();
            A.deca = false;
            go(SC_MENU);
        }
        break;

    case SC_RECORDS:
        if (hit((rect_t){40, 418, 190, 48})) {
            click();
            if (A.confirm_reset) {
                scores_clear_all();
                A.confirm_reset = false;
                audio_tone(300.0f, 150.0f, 200, 0.5f);
            } else {
                A.confirm_reset = true;
            }
        } else if (hit((rect_t){250, 418, 190, 48}) || A.in.btn_boot) {
            click();
            go(SC_MENU);
        }
        break;

    case SC_SETTINGS:
        if (hit((rect_t){56, 96, 178, 52})) {
            board_haptics_enable(!board_haptics_enabled());
            kayak_save_prefs();
            click();
        } else if (hit((rect_t){246, 96, 178, 52})) {
            audio_enable(!audio_enabled());
            kayak_save_prefs();
            click();
        } else if (hit((rect_t){56, 196, 70, 52})) {
            kayak_set_level(kayak_get_level() - 1);
            click();
        } else if (hit((rect_t){354, 196, 70, 52})) {
            kayak_set_level(kayak_get_level() + 1);
            click();
        } else if (hit((rect_t){170, 404, 140, 48}) || A.in.btn_boot) {
            click();
            go(SC_MENU);
        }
        break;
    }
}

/* ---------- scenes: render ---------- */

static void render_menu(void)
{
    char buf[40];
    background();
    gfx_text_c(240, 36, "STICKMAN", 6, C_YELLOW);
    gfx_text_c(240, 94, "DECATHLON", 5, C_WHITE);
    gfx_text_c(240, 142, "10 EVENTS - MOVE THE BOARD", 2, C_CYAN);
    button(R_DECA, "DECATHLON", true, C_YELLOW);
    button(R_EVENTS, "EVENTS", false, C_CYAN);
    button(R_RECORDS, "RECORDS", false, C_CYAN);
    button(R_SETTINGS, "SETTINGS", false, C_CYAN);
    const score_table_t *t = scores_get(EV_COUNT);
    if (t->n) {
        snprintf(buf, sizeof(buf), "BEST DECATHLON %ld PTS", (long)t->e[0].pts);
        gfx_text_c(240, 328, buf, 2, C_GOLD);
    }
    mascot();
}

static void render_events(void)
{
    char buf[32];
    background();
    gfx_text_c(240, 12, "EVENTS", 3, C_YELLOW);
    for (int i = 0; i < EV_COUNT; i++) {
        const rect_t r = event_tile(i);
        const bool ok = g_events[i] != NULL;
        gfx_fill_rect(r.x, r.y, r.w, r.h, ok ? C_DARK : RGB(20, 26, 40));
        gfx_fill_rect(r.x, r.y, 4, r.h, ok ? C_CYAN : C_GREY);
        snprintf(buf, sizeof(buf), "%d %s", i + 1, s_ev_names[i]);
        gfx_text(r.x + 12, r.y + 8, buf, 2, ok ? C_WHITE : C_GREY);
        format_best(i, buf, sizeof(buf));
        gfx_text(r.x + 12, r.y + 30, buf, 1, ok ? C_GOLD : C_GREY);
    }
    button((rect_t){170, 418, 140, 48}, "BACK", false, C_GREY);
}

static void render_intro(void)
{
    char buf[40];
    const event_def_t *ev = g_events[A.ev];
    background();
    mascot();
    gfx_fill_rect(24, 24, 432, 280, C_PANEL);
    gfx_fill_rect(24, 24, 432, 4, C_YELLOW);
    snprintf(buf, sizeof(buf), A.deca ? "DECATHLON - EVENT %d OF 10" : "EVENT %d", A.ev + 1);
    gfx_text_c(240, 42, buf, 2, C_CYAN);
    gfx_text_c(240, 72, ev->name, 4, C_WHITE);
    for (int i = 0; i < 4 && ev->how[i]; i++) {
        gfx_text_c(240, 132 + i * 26, ev->how[i], 2, C_WHITE);
    }
    format_best(A.ev, buf, sizeof(buf));
    char line[48];
    snprintf(line, sizeof(line), "RECORD %s", buf);
    gfx_text_c(240, 254, line, 2, C_GOLD);
    if (A.deca) {
        int tot = 0;
        for (int i = 0; i < EV_COUNT; i++) {
            tot += A.deca_pts[i];
        }
        snprintf(line, sizeof(line), "TOTAL SO FAR %d PTS", tot);
        gfx_text_c(240, 278, line, 2, C_YELLOW);
    }
    button(R_LEFT, A.deca ? "QUIT" : "BACK", false, C_GREY);
    button(R_RIGHT, "START", true, C_GREEN);
}

static void render_result(void)
{
    char buf[40], perf[24];
    const event_def_t *ev = g_events[A.ev];
    background();
    gfx_fill_rect(24, 16, 432, 290, C_PANEL);
    gfx_fill_rect(24, 16, 432, 4, A.rank == 0 ? C_GOLD : C_CYAN);
    gfx_text_c(240, 30, ev->name, 3, C_WHITE);
    event_format(ev, A.perf, perf, sizeof(perf));
    gfx_text_c(240, 66, perf, 5, A.perf < 0 ? C_RED : C_YELLOW);
    snprintf(buf, sizeof(buf), "+%d PTS", A.pts);
    gfx_text_c(240, 112, buf, 3, C_GREEN);
    if (A.rank == 0 && ((int)(A.t * 3) & 1) == 0) {
        gfx_text_c(240, 144, "NEW RECORD!", 3, C_GOLD);
    } else if (A.rank > 0) {
        snprintf(buf, sizeof(buf), "TOP 5 - RANK %d", A.rank + 1);
        gfx_text_c(240, 148, buf, 2, C_CYAN);
    }
    const score_table_t *t = scores_get(A.ev);
    for (int i = 0; i < t->n; i++) {
        event_format(ev, t->e[i].perf, perf, sizeof(perf));
        snprintf(buf, sizeof(buf), "%d. %-10s %s", i + 1, perf, t->e[i].name);
        gfx_text(80, 180 + i * 24, buf, 2, i == A.rank ? C_YELLOW : C_WHITE);
    }
    if (A.deca) {
        button(R_LEFT, "QUIT", false, C_GREY);
        button(R_RIGHT, next_event(A.ev) >= 0 ? "NEXT EVENT" : "FINISH", true, C_GREEN);
    } else {
        button(R_LEFT, "RETRY", false, C_CYAN);
        button(R_RIGHT, "EVENTS", true, C_GREEN);
    }
}

static void render_summary(void)
{
    char buf[48];
    background();
    gfx_fill_rect(24, 12, 432, 380, C_PANEL);
    gfx_fill_rect(24, 12, 432, 4, C_GOLD);
    gfx_text_c(240, 24, "DECATHLON DONE", 3, C_GOLD);
    for (int i = 0; i < EV_COUNT; i++) {
        if (A.deca_done[i]) {
            snprintf(buf, sizeof(buf), "%-14s %5d", s_ev_names[i], A.deca_pts[i]);
        } else {
            snprintf(buf, sizeof(buf), "%-14s    --", s_ev_names[i]);
        }
        gfx_text(52, 60 + i * 24, buf, 2, A.deca_done[i] ? C_WHITE : C_GREY);
    }
    snprintf(buf, sizeof(buf), "TOTAL %d", A.deca_total);
    gfx_text_c(240, 312, buf, 4, C_YELLOW);
    if (A.deca_rank == 0) {
        gfx_text_c(240, 352, "NEW BEST DECATHLON!", 2, C_GOLD);
    } else {
        gfx_text_c(240, 352, "WHAT A WORKOUT!", 2, C_CYAN);
    }
    stick_pose_t p;
    stick_pose_victory(&p, A.t);
    stick_shadow(400, 436, 0.8f);
    stick_draw(400, 436, 0.8f, &p, C_YELLOW, C_WHITE);
    button((rect_t){170, 404, 140, 48}, "MENU", true, C_GREEN);
}

static void render_records(void)
{
    char buf[48], perf[24];
    background();
    gfx_text_c(240, 12, "RECORDS", 3, C_YELLOW);
    for (int i = 0; i < EV_COUNT; i++) {
        format_best(i, perf, sizeof(perf));
        snprintf(buf, sizeof(buf), "%-14s %s", s_ev_names[i], perf);
        gfx_text(28, 52 + i * 30, buf, 2, g_events[i] ? C_WHITE : C_GREY);
    }
    const score_table_t *t = scores_get(EV_COUNT);
    if (t->n) {
        snprintf(buf, sizeof(buf), "DECATHLON      %ld PTS", (long)t->e[0].pts);
    } else {
        snprintf(buf, sizeof(buf), "DECATHLON      --");
    }
    gfx_text(28, 52 + 10 * 30 + 6, buf, 2, C_GOLD);
    button((rect_t){40, 418, 190, 48}, A.confirm_reset ? "SURE? TAP" : "RESET", A.confirm_reset, C_RED);
    button((rect_t){250, 418, 190, 48}, "BACK", false, C_GREY);
}

static void render_settings(void)
{
    char buf[32];
    background();
    gfx_text_c(240, 20, "SETTINGS", 4, C_CYAN);
    gfx_text(56, 76, "FEEL", 2, C_GREY);
    button((rect_t){56, 96, 178, 52}, board_haptics_enabled() ? "BUZZ ON" : "BUZZ OFF", board_haptics_enabled(), C_GREEN);
    button((rect_t){246, 96, 178, 52}, audio_enabled() ? "SOUND ON" : "SOUND OFF", audio_enabled(), C_GREEN);
    gfx_text(56, 176, "KAYAK RIVAL LEVEL", 2, C_GREY);
    button((rect_t){56, 196, 70, 52}, "-", false, C_GOLD);
    button((rect_t){354, 196, 70, 52}, "+", false, C_GOLD);
    snprintf(buf, sizeof(buf), "LV %d", kayak_get_level());
    gfx_text_c(240, 210, buf, 3, C_GOLD);
    static const int secs[10] = {66, 60, 55, 50, 47, 43, 39, 37, 35, 33};
    snprintf(buf, sizeof(buf), "~%d S PER 200 M", secs[kayak_get_level() - 1]);
    gfx_text_c(240, 262, buf, 2, C_WHITE);
    button((rect_t){170, 404, 140, 48}, "BACK", false, C_GREY);
}

static void render(void)
{
    switch (A.sc) {
    case SC_MENU:     render_menu(); break;
    case SC_EVENTS:   render_events(); break;
    case SC_INTRO:    render_intro(); break;
    case SC_PLAY:     g_events[A.ev]->render(); break;
    case SC_RESULT:   render_result(); break;
    case SC_SUMMARY:  render_summary(); break;
    case SC_RECORDS:  render_records(); break;
    case SC_SETTINGS: render_settings(); break;
    }
    if (A.touching && A.sc != SC_PLAY) {
        gfx_ring_alpha((float)A.in.tx, (float)A.in.ty, 20.0f, 3.0f, C_WHITE, 200);
    }
}

/* ---------- main loop ---------- */

static void read_input(void)
{
    int x, y;
    A.in.tap = false;
    A.touching = board_touch_read(&x, &y);
    if (A.touching) {
        A.in.tx = x;
        A.in.ty = y;
        A.in.tap = !A.touch_was;
    }
    A.touch_was = A.touching;
    A.in.btn_ai = board_btn_ai_pressed();
    A.in.btn_boot = board_btn_boot_pressed();
}

void app_run(void)
{
    gfx_init();
    motion_init();
    kayak_init();
    scores_init();
    memset(&A, 0, sizeof(A));
    A.jog_x = -40;
    go(SC_MENU);

    int64_t last = esp_timer_get_time();
    int64_t fps_t = last;
    int frames = 0;
    while (1) {
        const int64_t now = esp_timer_get_time();
        float dt = (now - last) / 1e6f;
        if (dt > 0.1f) {
            dt = 0.1f;
        }
        last = now;

        read_input();
        cue_tick(dt);
        update(dt);
        gfx_present(render);

        frames++;
        if (now - fps_t > 2000000) {
            ESP_LOGI(TAG, "fps=%d scene=%d ev=%d shake=%.1f/s energy=%.2fg", frames / 2, A.sc, A.ev,
                     motion_shake_rate(), motion_shake_energy());
            frames = 0;
            fps_t = now;
        }
        vTaskDelay(1);
    }
}
