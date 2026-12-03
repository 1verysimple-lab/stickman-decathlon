/*
 * Stickman Decathlon — app shell: menus, event flow, scoring, records, settings.
 *
 *   MENU ─┬─ DECATHLON ─> [LINEUP] ─> INTRO ─> PLAY ─> RESULT ─> (next event ...) ─> SUMMARY
 *         ├─ EVENTS ────> [LINEUP] ─> INTRO ─> PLAY ─> RESULT (retry / menu)
 *
 * Local multiplayer (hot seat): with 2+ athletes signed up, LINEUP picks up
 * to 4 of them. Every event is played by each of them in turn (INTRO says
 * whose turn it is), then STANDINGS ranks them and plays the winner's anthem.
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
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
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
#include "countries.h"
#include "players.h"
#include "rewind.h"
#include "online.h"
#include "ghost.h"
#include "nvs.h"
#include "qr_board.h"
#include "daily.h"
#include "trophies.h"
#include "music.h"
#include "esp_random.h"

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

typedef enum {
    SC_MENU, SC_EVENTS, SC_INTRO, SC_PLAY, SC_RESULT, SC_SUMMARY, SC_RECORDS, SC_SETTINGS,
    SC_PLAYERS, SC_NAME, SC_COUNTRY, SC_CARD, SC_REPLAY,
    SC_ONLINE, SC_WIFI_LIST, SC_WIFI_PASS,
    SC_LINEUP, SC_STANDINGS, SC_ABOUT, SC_QR, SC_DAILY, SC_TROPHY, SC_PHOTO, SC_TSETUP, SC_BRACKET, SC_CHAMPION,
} scene_t;

#define LU_MAX 4   /* athletes in one hot-seat session */

static const char *s_ev_names[EV_COUNT] = {
    "100 M DASH", "CYCLING 750M", "SHOT PUT", "DISCUS", "SWIM 200 M",
    "HIGH DIVING", "HAMMER", "JAVELIN", "ARCHERY", "KAYAK 200 M",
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
    /* who's playing: athlete slots in turn order (1 = solo) */
    int lu[LU_MAX], nlu, turn;
    bool lu_deca;            /* the lineup leads into a decathlon (else the event list) */
    float ev_perf[LU_MAX];   /* this event, per lineup athlete */
    int ev_pts[LU_MAX], ev_place[LU_MAX];
    int order[LU_MAX];       /* standings: lineup indices, best first */
    /* decathlon run */
    bool deca;
    int deca_pts[LU_MAX][EV_COUNT];
    bool deca_done[EV_COUNT];
    int deca_total[LU_MAX], deca_rank[LU_MAX];
    stick_ribbon_t rib;      /* menu mascot's headband ribbon */
    bool confirm_reset;
    float jog_x, jog_ph;     /* menu mascot */
    int place;               /* race finish (1 = won), 0 = not a race */
    bool anthem;             /* our anthem is playing on this screen */
    /* athlete editor */
    int edit_slot;
    char edit_name[PLAYER_NAME_LEN + 1];
    int edit_country;        /* carousel index */
    float car_pos;           /* carousel position (eases to edit_country) */
    float car_rest;          /* time resting on one flag (anthem preview) */
    float tilt0, tilt_rep;   /* carousel tilt baseline, repeat timer */
    int confirm_del;         /* athlete slot waiting for a second tap, -1 none */
    float chip_flash;        /* menu chip glow after a quick switch */
    board_batt_t batt;       /* last fuel-gauge reading */
    bool batt_ok;            /* there is a gauge and it answered */
    float batt_t;            /* time to the next reading */
    int bright;              /* screen brightness step: 0 high, 1 medium, 2 low */
    scene_t qr_back;         /* where BACK on the QR screen goes */
    bool daily;              /* playing the daily challenge */
    bool paused;             /* single events: hold the AI button to pause */
    float pop_t;             /* how long the current trophy popup has shown (-1 = new) */
    int troom_page;          /* trophy room: 0 = gear, 1.. = trophies */
    float photo_gap;         /* photo finish: margin to the nearest rival */
    float wind;              /* this event's weather */
    bool rain;
    bool wind_assisted;      /* 100 m with a tailwind over +2.0: no record */
    bool photo_won;
    float boot_hold;         /* how long the AI button has been held */
    bool forfeit;            /* pause menu > SKIP EVENT / GIVE UP */
    int twist;               /* its twist (twist_t) */
    int chip_dir;            /* which arrow was tapped: -1 / +1 */
    opp_mode_t opp;          /* who to race: my PB / nation / region / world record */
    char wifi_ssid[33];      /* network picked in the list */
    char wifi_pass[65];
    int kb_page;             /* password keyboard: 0 lower, 1 upper, 2 symbols */
    bool show_pass;
    struct { float x, y, vx, vy, rot; uint16_t c; } conf[40];   /* card confetti */
} A;

static void draw_card(int i, bool hilite, bool tools);
static void cup(int x, int y, uint16_t c);

/* the athlete whose turn it is (outside a session: the active one) */
static const player_t *me(void)
{
    const player_t *p = A.nlu > 0 ? player_get(A.lu[A.turn]) : player_active();
    return p && p->name[0] ? p : NULL;
}

static uint8_t my_country(void)
{
    const player_t *p = me();
    return p ? p->country : COUNTRY_NONE;
}

static const char *my_name(void)
{
    const player_t *p = me();
    return p ? p->name : "YOU";
}

static const char *my_cc(void);

/* profile slot of the athlete whose turn it is (-1 = nobody signed up) */
static int my_slot(void)
{
    return A.nlu > 0 ? A.lu[A.turn] : player_active_index();
}

/* this athlete's best in an event from the local records, or -1 */
static float my_pb(int ev)
{
    const score_table_t *t = scores_get(ev);
    for (int i = 0; i < t->n; i++) {   /* sorted best first */
        if (!strcmp(t->e[i].name, my_name()) && t->e[i].country == my_country()) {
            return t->e[i].perf;
        }
    }
    return -1.0f;
}

static const player_t *lu_player(int i)
{
    const player_t *p = player_get(A.lu[i]);
    return p && p->name[0] ? p : NULL;
}

static uint8_t lu_country(int i)
{
    const player_t *p = lu_player(i);
    return p ? p->country : COUNTRY_NONE;
}

static int athlete_count(void)
{
    int n = 0;
    for (int i = 0; i < PLAYER_MAX; i++) {
        n += player_get(i)->name[0] != 0;
    }
    return n;
}

/* menu quick switch: the next signed-up athlete in direction dir (wraps) */
static void cycle_athlete(int dir)
{
    const int cur = player_active_index();
    for (int k = 1; k <= PLAYER_MAX; k++) {
        const int i = ((cur + dir * k) % PLAYER_MAX + PLAYER_MAX) % PLAYER_MAX;
        if (player_get(i)->name[0]) {
            if (i != cur) {
                player_set_active(i);
                A.chip_flash = 1.0f;
                A.chip_dir = dir;
                A.rib.init = false;   /* new headband colours: restart the ribbon */
                audio_play_pitch(SND_BELL, 0.4f, dir > 0 ? 1.3f : 1.1f);
                board_vibrate(15);
            }
            return;
        }
    }
}

/* ---------- battery + screen brightness ---------- */

static const uint8_t s_bright_lv[3] = {255, 150, 70};

static void bright_apply(bool save)
{
    board_set_brightness(s_bright_lv[A.bright]);
    nvs_handle_t h;
    if (save && nvs_open("deca", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "bright", (uint8_t)A.bright);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void bright_load(void)
{
    uint8_t b = 0, m = 1;
    nvs_handle_t h;
    if (nvs_open("deca", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "bright", &b);
        nvs_get_u8(h, "music", &m);
        nvs_close(h);
    }
    music_enable(m != 0);
    A.bright = b < 3 ? b : 0;
    bright_apply(false);
}

static uint16_t batt_colour(void)
{
    return A.batt.charging ? C_CYAN : A.batt.pct < 15 ? C_RED : A.batt.pct < 35 ? C_ORANGE : C_GREEN;
}

/* small battery: outline, fill to the charge, a bolt while charging */
static void batt_icon(int x, int y, bool with_pct)
{
    if (!A.batt_ok) {
        return;
    }
    const uint16_t c = batt_colour();
    gfx_fill_rect(x, y, 34, 16, C_WHITE);
    gfx_fill_rect(x + 2, y + 2, 30, 12, C_DARK);
    gfx_fill_rect(x + 34, y + 5, 3, 6, C_WHITE);
    gfx_fill_rect(x + 3, y + 3, (28 * A.batt.pct + 50) / 100, 10, c);
    if (A.batt.charging) {
        const float xs[4] = {x + 19.0f, x + 12.0f, x + 17.0f, x + 15.0f};
        const float ys[4] = {y + 1.0f, y + 9.0f, y + 8.0f, y + 15.0f};
        gfx_fill_quad(xs, ys, C_WHITE);
    }
    if (with_pct) {
        char buf[8];
        snprintf(buf, sizeof(buf), "%d%%", A.batt.pct);
        gfx_text(x - 6 - gfx_text_width(buf, 2), y + 1, buf, 2, c);
    }
}

/* jersey + headband for a nation */
static void colours_of(uint8_t c, uint16_t *body, uint16_t *band)
{
    if (c < g_country_count) {
        *body = g_countries[c].main;
        *band = g_countries[c].second != g_countries[c].main ? g_countries[c].second : RGB(255, 255, 255);
    } else {
        *body = RGB(255, 214, 60);
        *band = RGB(229, 57, 53);
    }
}

static uint16_t my_jersey(void)
{
    const uint8_t c = my_country();
    return c < g_country_count ? g_countries[c].main : RGB(255, 214, 60);
}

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

/* screens with the menu theme playing */
static bool music_scene(scene_t sc)
{
    switch (sc) {
    case SC_MENU: case SC_EVENTS: case SC_RECORDS: case SC_SETTINGS: case SC_PLAYERS: case SC_LINEUP:
    case SC_ABOUT: case SC_QR: case SC_DAILY: case SC_TROPHY: case SC_TSETUP: case SC_BRACKET:
    case SC_ONLINE: case SC_WIFI_LIST: case SC_WIFI_PASS:
        return true;
    default:
        return false;
    }
}

static void go(scene_t sc)
{
    A.paused = false;
    A.sc = sc;
    A.t = 0.0f;
    A.confirm_reset = false;
    A.confirm_del = -1;
    A.anthem = false;
    if (!(music_playing() && music_scene(sc))) {
        audio_tune_stop();   /* scenes that want an anthem start it after go() */
        music_release();
    }
}

static void play_my_anthem(float gain)
{
    music_release();
    if (my_country() < g_country_count) {
        country_anthem_play(my_country(), gain);
        A.anthem = true;
    }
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

/* the menu jogger: the athlete in national colours, carrying the flag */
/* the athlete's look: nation colours plus the trophy gear they've switched on */
static void player_look(uint16_t *body, uint16_t *band)
{
    colours_of(my_country(), body, band);
    const uint8_t gear = gear_worn(my_slot());
    if (gear & STICK_GEAR_GOLD) {
        *band = RGB(255, 200, 40);
    }
    stick_player_set(*body, *band);
    stick_player_gear(gear);
    stick_player_dance(dance_of(my_slot()));
}

#define MASCOT_Y 464   /* the flag bearer runs in his own lane at the bottom */

static void mascot(void)
{
    const uint8_t c = my_country();
    uint16_t body, band;
    player_look(&body, &band);
    stick_pose_t p;
    stick_pose_run(&p, A.jog_ph, 0.35f);
    const bool flag = c < g_country_count;
    if (flag) {
        p.sh[1] = 1.95f;   /* near arm up and forward, gripping the pole */
        p.elb[1] = 0.55f;
    }
    stick_shadow(A.jog_x, MASCOT_Y, 0.8f);
    stick_style_me(&A.rib);
    stick_draw(A.jog_x, MASCOT_Y, 0.8f, &p, body, C_WHITE);
    if (flag) {
        float hx, hy;
        stick_hand(A.jog_x, MASCOT_Y, 0.8f, &p, 1, &hx, &hy);
        const float top = hy - 44.0f;
        /* the cloth streams back from the pole as he runs */
        flag_draw_flip(c, hx - 47.0f, top + 1.0f, 46, 31, 3.5f, A.t * 8.0f);
        gfx_fill_rect((int)hx - 1, (int)top, 3, (int)(hy + 20.0f - top), RGB(225, 225, 235));
        gfx_fill_circle((int)hx, (int)top - 1, 3, C_GOLD);
    }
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

static const rect_t R_DECA = {40, 176, 126, 52}, R_EVENTS = {177, 176, 126, 52}, R_KO = {314, 176, 126, 52};
static const rect_t R_DAILY = {40, 296, 400, 46};
/* pause menu: RESUME, RECALIBRATE (events that zero the tilt), then RESTART + QUIT, or in a
 * decathlon / the daily (no do-overs there) SKIP EVENT / GIVE UP, which scores a no-mark */
enum { PI_GO, PI_RECAL, PI_AGAIN, PI_QUIT, PI_SKIP };
static int pause_items(int *it)
{
    int n = 0;
    it[n++] = PI_GO;
    if (g_events[A.ev]->recal) {
        it[n++] = PI_RECAL;
    }
    if (A.daily || A.deca) {
        it[n++] = PI_SKIP;
    } else {
        it[n++] = PI_AGAIN;
        it[n++] = PI_QUIT;
    }
    return n;
}
static rect_t pause_rect(int i)
{
    return (rect_t){90, 150 + i * 66, 300, 54};
}
static const char *const s_twist_short[3] = {"", "TURBO", "MIRROR"};
static const rect_t R_RECORDS = {40, 236, 126, 52}, R_TROPHY = {177, 236, 126, 52}, R_SETTINGS = {314, 236, 126, 52};
static const rect_t R_LEFT = {40, 316, 190, 52}, R_RIGHT = {250, 316, 190, 52};
static const rect_t R_REPLAY = {150, 380, 180, 46};

static rect_t event_tile(int i)
{
    return (rect_t){i % 2 ? 246 : 24, 52 + (i / 2) * 50, 210, 46};
}

/* the stadium events have weather */
static bool outdoor(int ev)
{
    return ev == EV_100M || ev == EV_SHOTPUT || ev == EV_DISCUS || ev == EV_HAMMER || ev == EV_JAVELIN;
}

static void roll_weather(void)
{
    float wind = 0.0f;
    bool rain = false;
    if (!A.daily && outdoor(A.ev)) {
        const uint32_t r = esp_random() % 100;
        const float u = (esp_random() & 0xFFFF) / 65535.0f;
        if (r < 40) {
            wind = (u - 0.5f) * 1.0f;                                  /* calm */
        } else if (r < 85) {
            wind = (1.0f + 2.5f * u) * ((esp_random() & 1) ? 1.0f : -1.0f);   /* windy */
        } else {
            rain = true;
            wind = (u - 0.5f) * 2.0f;
        }
    }
    A.wind = roundf(wind * 10.0f) / 10.0f;
    A.rain = rain;
}

static void start_event(int ev)
{
    A.ev = ev;
    A.turn = 0;
    roll_weather();
    go(SC_INTRO);
}

/* ---------- knockout tournament ---------- */

static struct {
    bool on;
    int n;                   /* entrants */
    int8_t seed[PLAYER_MAX]; /* athlete slots in seed order */
    int size;                /* bracket size: 2, 4 or 8 */
    int8_t node[15];         /* heap: leaves size-1.. = entrants (-1 bye), inner = winner (-2 not played) */
    int ev_mode;             /* -1 = a random event each match, else that event */
    int match;               /* node being played, -1 none */
    int last_ev;
} T = {.ev_mode = -1, .match = -1, .last_ev = -1};

static void t_build(void)
{
    T.size = T.n <= 2 ? 2 : T.n <= 4 ? 4 : 8;
    static const int8_t order8[8] = {1, 8, 5, 4, 3, 6, 7, 2}, order4[4] = {1, 4, 3, 2}, order2[2] = {1, 2};
    const int8_t *ord = T.size == 8 ? order8 : T.size == 4 ? order4 : order2;
    for (int i = 0; i < 15; i++) {
        T.node[i] = -2;
    }
    for (int k = 0; k < T.size; k++) {
        T.node[T.size - 1 + k] = ord[k] <= T.n ? T.seed[ord[k] - 1] : -1;   /* empty seed = a bye */
    }
    T.match = -1;
    T.last_ev = -1;
}

/* walk byes through, then the next match to play (deepest round, left first); -1 = all done */
static int t_next(void)
{
    for (int i = T.size - 2; i >= 0; i--) {
        const int a = T.node[2 * i + 1], b = T.node[2 * i + 2];
        if (T.node[i] == -2 && a != -2 && b != -2 && (a == -1 || b == -1)) {
            T.node[i] = a == -1 ? b : a;
        }
    }
    int levels = 0;
    for (int n = T.size; n > 1; n >>= 1) {
        levels++;
    }
    for (int d = levels - 1; d >= 0; d--) {
        for (int i = (1 << d) - 1; i <= (1 << (d + 1)) - 2; i++) {
            if (T.node[i] == -2 && T.node[2 * i + 1] >= 0 && T.node[2 * i + 2] >= 0) {
                return i;
            }
        }
    }
    return -1;
}

static bool t_is_final(int node)
{
    return node == 0;
}

static int t_pick_event(void)
{
    if (T.ev_mode >= 0) {
        return T.ev_mode;
    }
    for (int tries = 0; tries < 20; tries++) {
        const int e = (int)(esp_random() % EV_COUNT);
        if (g_events[e] && e != T.last_ev) {
            return e;
        }
    }
    return EV_100M;
}

static void t_play(void)
{
    const int i = t_next();
    if (i < 0) {
        return;
    }
    T.match = i;
    A.nlu = 2;
    A.lu[0] = T.node[2 * i + 1];
    A.lu[1] = T.node[2 * i + 2];
    A.turn = 0;
    A.deca = false;
    A.daily = false;
    const int ev = t_pick_event();
    T.last_ev = ev;
    start_event(ev);
}

/* the session's lineup is ready: off to the first event (or the list) */
static void begin_session(void)
{
    memset(A.deca_pts, 0, sizeof(A.deca_pts));
    memset(A.deca_done, 0, sizeof(A.deca_done));
    A.turn = 0;
    if (A.lu_deca) {
        A.deca = true;
        start_event(first_event());
    } else {
        A.deca = false;
        go(SC_EVENTS);
    }
}

/* rank the lineup: by points, then the raw mark; no-marks last */
static float mark_key(int i)
{
    if (A.ev_perf[i] < 0.0f) {
        return -1e9f;
    }
    return g_events[A.ev]->lower_better ? -A.ev_perf[i] : A.ev_perf[i];
}

static void rank_lineup(bool by_total)
{
    for (int i = 0; i < A.nlu; i++) {
        A.order[i] = i;
    }
    for (int i = 1; i < A.nlu; i++) {   /* insertion sort, 4 at most */
        const int v = A.order[i];
        int j = i - 1;
        while (j >= 0) {
            const int u = A.order[j];
            const bool better = by_total ? A.deca_total[v] > A.deca_total[u]
                                : (A.ev_pts[v] > A.ev_pts[u] ||
                                   (A.ev_pts[v] == A.ev_pts[u] && mark_key(v) > mark_key(u)));
            if (!better) {
                break;
            }
            A.order[j + 1] = u;
            j--;
        }
        A.order[j + 1] = v;
    }
}

static void play_my_anthem(float gain);

/* everyone has had a go at this event */
static void open_standings(void)
{
    rank_lineup(false);
    A.turn = A.order[0];   /* "me" = the winner, for the flag and the anthem */
    if (A.nlu > 1 && A.ev_perf[A.turn] >= 0.0f) {
        trophy_award(my_slot(), TR_PARTY);
    }
    go(SC_STANDINGS);
    audio_play(SND_CHEER, 0.5f);
    board_vibrate(150);
    if (my_country() < g_country_count) {
        play_my_anthem(0.55f);
    } else {
        audio_play(SND_FANFARE, 0.6f);
    }
}

static void deca_finish(void)
{
    for (int i = 0; i < A.nlu; i++) {
        A.turn = i;
        A.deca_total[i] = 0;
        for (int e = 0; e < EV_COUNT; e++) {
            A.deca_total[i] += A.deca_pts[i][e];
        }
        A.deca_rank[i] = scores_submit(EV_COUNT, (float)A.deca_total[i], A.deca_total[i], my_name(), my_country());
        trophy_award(my_slot(), TR_DECATHLETE);
        if (A.deca_total[i] >= 8000) {
            trophy_award(my_slot(), TR_CLUB_8000);
        }
        if (A.deca_total[i] >= 9000) {
            trophy_award(my_slot(), TR_CLUB_9000);
        }
    }
    rank_lineup(true);
    A.turn = A.order[0];
    go(SC_SUMMARY);
    audio_play(SND_HORN, 0.5f);
    audio_play(SND_CHEER, 0.6f);
    play_my_anthem(0.55f);
}

/* Records from before the trophy room count too: award the milestones every
 * athlete has already reached (quietly, no popups at boot). */
static void trophies_from_records(void)
{
    static const struct { int ev; float v; trophy_id_t t; } ms[] = {
        {EV_100M, 11.0f, TR_100M}, {EV_CYCLE, 66.0f, TR_CYCLE}, {EV_SHOTPUT, 22.5f, TR_SHOT},
        {EV_DISCUS, 68.0f, TR_DISCUS}, {EV_SWIM, 48.0f, TR_SWIM}, {EV_DIVING, 25.0f, TR_DIVE},
        {EV_HAMMER, 50.0f, TR_HAMMER}, {EV_JAVELIN, 55.0f, TR_JAVELIN}, {EV_ARCHERY, 56.0f, TR_ARCHERY},
        {EV_KAYAK, 36.0f, TR_KAYAK},
    };
    for (int slot = 0; slot < PLAYER_MAX; slot++) {
        const player_t *pl = player_get(slot);
        if (!pl || !pl->name[0]) {
            continue;
        }
        int events = 0;
        for (int e = 0; e <= EV_COUNT; e++) {
            const score_table_t *t = scores_get(e);
            for (int i = 0; i < t->n; i++) {
                const score_entry_t *x = &t->e[i];
                if (strcmp(x->name, pl->name) || x->country != pl->country) {
                    continue;
                }
                if (e == EV_COUNT) {   /* decathlon totals */
                    trophy_award(slot, TR_DECATHLETE);
                    if (x->pts >= 8000) {
                        trophy_award(slot, TR_CLUB_8000);
                    }
                    if (x->pts >= 9000) {
                        trophy_award(slot, TR_CLUB_9000);
                    }
                    continue;
                }
                {   /* any of their results that reaches the mark */
                    for (size_t m = 0; m < sizeof(ms) / sizeof(ms[0]); m++) {
                        if (ms[m].ev == e && g_events[e] &&
                                (g_events[e]->lower_better ? x->perf < ms[m].v : x->perf >= ms[m].v)) {
                            trophy_award(slot, ms[m].t);
                        }
                    }
                }
            }
            for (int i = 0; e < EV_COUNT && i < t->n; i++) {
                if (!strcmp(t->e[i].name, pl->name) && t->e[i].country == pl->country) {
                    events++;
                    break;
                }
            }
        }
        if (events == EV_COUNT) {
            trophy_award(slot, TR_ALL_ROUNDER);
        }
    }
    trophy_popup_clear();
}

/* milestones and specials after one event (for the athlete who just went) */
static void check_trophies(void)
{
    const int slot = my_slot();
    const event_def_t *ev = g_events[A.ev];
    const float p = A.perf;
    if (slot < 0) {
        return;
    }
    const bool counts = !(A.daily && A.twist != TWIST_NONE);
    static const struct { int ev; float v; trophy_id_t t; } ms[] = {
        {EV_100M, 11.0f, TR_100M}, {EV_CYCLE, 66.0f, TR_CYCLE}, {EV_SHOTPUT, 22.5f, TR_SHOT},
        {EV_DISCUS, 68.0f, TR_DISCUS}, {EV_SWIM, 48.0f, TR_SWIM}, {EV_DIVING, 25.0f, TR_DIVE},
        {EV_HAMMER, 50.0f, TR_HAMMER}, {EV_JAVELIN, 55.0f, TR_JAVELIN}, {EV_ARCHERY, 56.0f, TR_ARCHERY},
        {EV_KAYAK, 36.0f, TR_KAYAK},
    };
    if (p >= 0.0f && counts) {
        for (size_t i = 0; i < sizeof(ms) / sizeof(ms[0]); i++) {
            if (ms[i].ev == A.ev && (ev->lower_better ? p < ms[i].v : p >= ms[i].v)) {
                trophy_award(slot, ms[i].t);
            }
        }
        const float tgt = arena_target();
        const bool beat = tgt > 0.0f && (ev->lower_better ? p < tgt : p > tgt);
        if (beat && A.opp == OPP_WORLD) {
            trophy_award(slot, TR_WORLD);
        }
        if (beat && A.opp == OPP_NATION) {
            trophy_award(slot, TR_NATION_BEST);
        }
    }
    if (A.place == 1) {
        trophy_award(slot, TR_FIRST_GOLD);
    }
    const ghost_t *g = ghost_active();
    if (g && ghost_is_race(A.ev) && p > 0.0f && p < g->fin) {
        trophy_award(slot, TR_GHOST_BUSTER);
    }
    if (A.ev == EV_SWIM && p > 0.0f && trophy_notes(NOTE_PERFECT_TURN) >= 3) {
        trophy_award(slot, TR_FLIP_TURNER);
    }
    if (A.ev == EV_DIVING && trophy_notes(NOTE_DIVE_COMBO3) > 0) {
        trophy_award(slot, TR_COMBO_KING);
    }
    if (A.daily) {
        if (A.twist == TWIST_TURBO && p >= 0.0f) {
            trophy_award(slot, TR_TURBO);
        }
        if (daily_streak() >= 3) {
            trophy_award(slot, TR_STREAK_3);
        }
        if (daily_streak() >= 7) {
            trophy_award(slot, TR_STREAK_7);
        }
    }
    /* a result in all ten events (local records) */
    int done = 0;
    for (int e = 0; e < EV_COUNT; e++) {
        const score_table_t *t = scores_get(e);
        for (int i = 0; i < t->n; i++) {
            if (!strcmp(t->e[i].name, my_name()) && t->e[i].country == my_country()) {
                done++;
                break;
            }
        }
    }
    if (done == EV_COUNT) {
        trophy_award(slot, TR_ALL_ROUNDER);
    }
}

static void finish_event(void)
{
    const event_def_t *ev = g_events[A.ev];
    A.perf = A.forfeit ? -1.0f : ev->result();
    A.forfeit = false;
    /* a twisted daily is a different game: it doesn't touch your records or ghosts */
    /* like real athletics: a 100 m with a tailwind over +2.0 m/s is wind assisted */
    A.wind_assisted = A.ev == EV_100M && arena_wind() > 2.0f;
    const bool counts = !(A.daily && A.twist != TWIST_NONE) && !A.wind_assisted;
    if (A.daily) {
        daily_record(my_slot(), A.perf, ev->lower_better);
    }
    if (counts && A.perf > 0.0f && my_cc()) {
        ghost_finish(A.ev, my_slot(), A.perf, my_name(), my_cc());
    }
    A.pts = event_points(ev, A.perf);
    A.rank = (counts && A.perf >= 0.0f) ? scores_submit(A.ev, A.perf, A.pts, my_name(), my_country()) : -1;
    A.place = (ev->place && A.perf >= 0.0f) ? ev->place() : 0;
    A.ev_perf[A.turn] = A.perf;
    A.ev_pts[A.turn] = A.pts;
    A.ev_place[A.turn] = A.place;
    if (A.deca) {
        A.deca_pts[A.turn][A.ev] = A.pts;
        A.deca_done[A.ev] = true;
    }
    ESP_LOGI(TAG, "%s: %s perf %.2f -> %d pts (rank %d, place %d)", ev->name, my_name(), A.perf, A.pts, A.rank,
             A.place);
    check_trophies();
    /* a photo finish: the line, frozen, when it was that close */
    const float gp = (ev->gap && A.perf > 0.0f) ? ev->gap() : -1.0f;
    if (gp >= 0.0f && gp < 0.05f && rewind_show_finish()) {
        A.photo_gap = gp;
        A.photo_won = A.place == 1;
        go(SC_PHOTO);
        audio_play_pitch(SND_CLACK, 0.8f, 0.7f);   /* shutter */
        board_vibrate(60);
    } else {
        go(SC_RESULT);
    }
    /* a win or a record: your anthem (or the fanfare if you have no nation yet) */
    const bool glory = A.rank == 0 || A.place == 1;
    if (glory) {
        audio_play(SND_CHEER, 0.45f);
        board_vibrate(200);
        if (my_country() < g_country_count) {
            play_my_anthem(0.55f);
        } else {
            audio_play(SND_FANFARE, 0.6f);
        }
    } else if (A.perf < 0.0f) {
        audio_play(SND_OOH, 0.55f);
    } else if (A.pts >= 850) {
        audio_play(SND_CHEER, 0.45f);
    }
}

/* athlete screens */
static const rect_t R_CHIP = {100, 128, 280, 40};
static const rect_t R_BACK_LOW = {170, 418, 140, 48};   /* BACK at the bottom of the settings screens */
enum { SET_SOUND, SET_MUSIC, SET_BUZZ, SET_SCREEN, SET_BATT, SET_ONLINE, SET_QR, SET_ABOUT, SET_ROWS };
static rect_t set_row(int i)
{
    return (rect_t){20, 62 + i * 44, 440, 40};
}
static const rect_t R_CHIP_PREV = {50, 128, 46, 40};   /* quick switch arrows */
static const rect_t R_CHIP_NEXT = {384, 128, 46, 40};
#define KEY_COLS 7
static const char *const s_keys = "ABCDEFGHIJKLMNOPQRSTUVWXYZ-.0123456789";   /* + SPACE, DEL */
#define NKEYS 38

static rect_t key_rect(int i)
{
    if (i >= NKEYS) {   /* SPACE (i = NKEYS) and DEL (i = NKEYS + 1) share the last row */
        return (rect_t){23 + (i == NKEYS ? 3 : 5) * 62, 112 + 5 * 46, 2 * 62 - 4, 42};
    }
    return (rect_t){23 + (i % KEY_COLS) * 62, 112 + (i / KEY_COLS) * 46, 58, 42};
}

/* 8 athletes: 2 columns x 4 rows */
static rect_t athlete_card(int i)
{
    return (rect_t){16 + (i % 2) * 228, 58 + (i / 2) * 82, 220, 76};
}

static rect_t card_edit(rect_t r)
{
    return (rect_t){r.x + 72, r.y + 48, 72, 24};
}

static rect_t card_del(rect_t r)
{
    return (rect_t){r.x + r.w - 44, r.y + 48, 36, 24};
}

static int lineup_pos(int slot)
{
    for (int i = 0; i < A.nlu; i++) {
        if (A.lu[i] == slot) {
            return i;
        }
    }
    return -1;
}

static void begin_session(void);

/* DECATHLON / EVENTS pressed: pick who's playing when there's a choice */
static void open_lineup(bool deca)
{
    A.lu_deca = deca;
    A.turn = 0;
    A.nlu = 1;
    A.lu[0] = player_active_index();
    if (athlete_count() < 2) {
        begin_session();
        return;
    }
    go(SC_LINEUP);
}

static void open_editor(int slot)
{
    const player_t *p = player_get(slot);
    A.edit_slot = slot;
    snprintf(A.edit_name, sizeof(A.edit_name), "%s", p && p->name[0] ? p->name : "");
    A.edit_country = (p && p->name[0] && p->country < g_country_count) ? p->country : 0;
    A.car_pos = (float)A.edit_country;
    go(SC_NAME);
}

static void start_card(void)
{
    go(SC_CARD);
    const country_t *c = &g_countries[my_country() < g_country_count ? my_country() : 0];
    for (int i = 0; i < 40; i++) {
        A.conf[i].x = 240.0f + (arena_frand() - 0.5f) * 80.0f;
        A.conf[i].y = 120.0f;
        A.conf[i].vx = (arena_frand() - 0.5f) * 420.0f;
        A.conf[i].vy = -150.0f - arena_frand() * 300.0f;
        A.conf[i].rot = arena_frand() * 6.28f;
        A.conf[i].c = i % 3 == 0 ? c->main : (i % 3 == 1 ? c->second : C_WHITE);
    }
    audio_play(SND_CHEER, 0.5f);
    play_my_anthem(0.6f);
    board_vibrate(150);
}

static void carousel_step(int d)
{
    A.edit_country = (A.edit_country + d + g_country_count) % g_country_count;
    /* keep car_pos continuous across the wrap */
    if (A.edit_country - A.car_pos > g_country_count / 2) {
        A.car_pos += g_country_count;
    } else if (A.car_pos - A.edit_country > g_country_count / 2) {
        A.car_pos -= g_country_count;
    }
    A.car_rest = 0.0f;
    audio_tune_stop();
    audio_play_pitch(SND_CLACK, 0.5f, 1.2f);
    board_vibrate(12);
}

/* ---------- online screens ---------- */

static const char *const s_opp_names[OPP_COUNT] = {"MY PB", "NATION", "REGION", "WORLD"};
static const char *const s_opp_short[OPP_COUNT] = {"PB", "NR", "RR", "WR"};

static rect_t opp_btn(int i)
{
    return (rect_t){36 + i * 104, 228, 96, 30};
}

static const char *my_cc(void)
{
    return my_country() < g_country_count ? g_countries[my_country()].code : NULL;
}

/* full keyboard for Wi-Fi passwords: 4 rows of 10 + a bottom row */
#define KB_COLS 10
static const char *const s_kb[3] = {
    "1234567890qwertyuiopasdfghjkl-zxcvbnm._@",
    "1234567890QWERTYUIOPASDFGHJKL-ZXCVBNM._@",
    "!#$%&*()=+[]{};:'\",<>/?|~^`_-@ ",
};

static rect_t kb_key(int i)
{
    return (rect_t){12 + (i % KB_COLS) * 46, 150 + (i / KB_COLS) * 50, 42, 44};
}

/* bottom row: page, SPACE, DEL, SHOW, OK */
static rect_t kb_fn(int i)
{
    static const int xs[5] = {12, 104, 242, 334, 380}, ws[5] = {88, 134, 88, 42, 88};
    if (i == 4) {
        return (rect_t){380 - 4, 352, 92, 44};
    }
    return (rect_t){xs[i], 352, ws[i], 44};
}

static void kb_type(char *buf, int max, char ch)
{
    const int len = (int)strlen(buf);
    if (len < max) {
        buf[len] = ch;
        buf[len + 1] = 0;
    }
}

/* off the start line: opponent, ghost, colours, then the event itself */
static void begin_play(void)
{
    motion_reset();
    /* the record to race: cached from the last sync (or none = your PB) */
    {
        char who[24] = "";
        const float rec = A.opp == OPP_PB ? my_pb(A.ev)
                          : online_record(g_events[A.ev], A.opp, my_cc(), who, sizeof(who));
        if (A.opp == OPP_PB) {
            snprintf(who, sizeof(who), "%s", my_name());
        }
        arena_set_target(rec, s_opp_short[A.opp], who);
        /* ghost racing: the recorded run of that record (or your PB) */
        ghost_select(A.ev, A.opp, my_slot(), my_name(), my_cc() ? my_cc() : "");
        ghost_rec_begin();
        const float pace = rec > 0.0f ? rec : my_pb(EV_KAYAK);
        if (A.ev == EV_KAYAK && pace <= 0.0f) {
            kayak_set_level(3);   /* a new athlete: a beginner's rival (~55 s) */
        } else if (A.ev == EV_KAYAK) {
            /* no ghost yet: the CPU paces itself on the record or your PB */
            static const int secs[10] = {66, 60, 55, 50, 47, 43, 39, 37, 35, 33};
            int best = 0;
            for (int i = 1; i < 10; i++) {
                if (fabsf(secs[i] - pace) < fabsf(secs[best] - pace)) {
                    best = i;
                }
            }
            kayak_set_level(best + 1);
        }
    }
    /* the athlete wears the nation's colours: jersey + headband */
    {
        uint16_t body, band;
        player_look(&body, &band);
    }
    trophy_notes_clear();
    arena_set_weather(outdoor(A.ev) ? A.wind : 0.0f, outdoor(A.ev) && A.rain,
                      outdoor(A.ev) && gear_on(my_slot(), GEAR_NIGHT));
    {
        /* the rivals: three other nations */
        uint8_t nat[3];
        for (int i = 0; i < 3; i++) {
            bool ok;
            do {
                nat[i] = (uint8_t)(esp_random() % (uint32_t)g_country_count);
                ok = nat[i] != my_country();
                for (int j = 0; j < i; j++) {
                    ok = ok && nat[j] != nat[i];
                }
            } while (!ok);
        }
        arena_set_rivals(nat);
    }
    kayak_set_ai_button(A.daily || A.deca);   /* otherwise the AI button is the pause button */
    rewind_begin(g_events[A.ev]);
    g_events[A.ev]->start();
    go(SC_PLAY);
}

static void update(float dt)
{
    A.t += dt;
    motion_set_mirror(A.sc == SC_PLAY && A.daily && A.twist == TWIST_MIRROR);   /* daily MIRROR */
    music_update(music_scene(A.sc) && !A.anthem);
    {
        trophy_id_t t;
        int slot;
        if (A.sc != SC_PLAY && A.sc != SC_REPLAY && trophy_popup_peek(&t, &slot)) {
            if (A.pop_t <= 0.0f) {
                audio_play(SND_FANFARE, 0.55f);
                board_vibrate(120);
                A.pop_t = 0.0001f;
            }
            A.pop_t += dt;
            const bool tap = A.in.tap;
            A.in.tap = false;   /* taps belong to the popup while it's up */
            if (A.pop_t > 2.8f || (A.pop_t > 0.6f && tap)) {
                trophy_popup_pop();
                A.pop_t = 0.0f;
            }
        }
    }
    A.batt_t -= dt;
    if (A.batt_t <= 0.0f) {
        A.batt_t = 5.0f;
        A.batt_ok = board_battery_read(&A.batt);
        if (A.batt_ok) {
            ESP_LOGI(TAG, "battery %d%% %d mV %d mA%s", A.batt.pct, A.batt.mv, A.batt.ma,
                     A.batt.charging ? " (charging)" : "");
        }
    }
    A.jog_ph += dt * 9.0f;
    A.jog_x += dt * 60.0f;
    if (A.jog_x > LCD_W + 40) {
        A.jog_x = -40;
    }

    if (A.sc == SC_MENU || A.sc == SC_INTRO) {
        /* the jogger's ribbon (he wraps around: start it fresh) */
        stick_pose_t jp;
        stick_pose_run(&jp, A.jog_ph, 0.35f);
        if (A.jog_x < -30.0f) {
            A.rib.init = false;
        }
        stick_ribbon_follow(&A.rib, A.jog_x, MASCOT_Y, 0.8f, &jp, -110.0f, 0.0f, dt);
    }

    switch (A.sc) {
    case SC_MENU:
        A.nlu = 0;   /* no session: "me" is the active athlete */
        A.daily = false;
        T.on = false;
        {
            static bool confirmed;
            if (!confirmed && A.t > 3.0f) {
                online_mark_good();   /* a new update runs fine: keep it */
                confirmed = true;
            }
        }
        A.chip_flash = fmaxf(0.0f, A.chip_flash - dt * 3.0f);
        if (athlete_count() > 1 && (hit(R_CHIP_PREV) || hit(R_CHIP_NEXT))) {
            cycle_athlete(hit(R_CHIP_PREV) ? -1 : 1);
        } else if (hit(R_CHIP)) {
            click();
            if (player_active()) {
                go(SC_PLAYERS);
            } else {
                open_editor(0);
            }
        } else if (hit(R_DECA)) {
            click();
            open_lineup(true);
        } else if (hit(R_KO)) {
            click();
            T.on = false;
            T.n = 0;
            go(SC_TSETUP);
        } else if (hit(R_EVENTS)) {
            click();
            open_lineup(false);
        } else if (hit(R_DAILY)) {
            click();
            go(SC_DAILY);
        } else if (hit(R_TROPHY)) {
            click();
            A.troom_page = 1;
            go(SC_TROPHY);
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
        for (int i = 0; i < OPP_COUNT; i++) {
            if (hit(opp_btn(i))) {
                click();
                A.opp = (opp_mode_t)i;
            }
        }
        if (hit(R_RIGHT) || A.in.btn_ai) {
            click();
            begin_play();
        } else if (hit(R_LEFT) || A.in.btn_boot) {
            click();
            A.deca = false;
            go(A.daily ? SC_DAILY : T.on ? SC_BRACKET : SC_MENU);
        }
        break;

    case SC_PLAY: {
        /* hold the AI button (on top) for the pause menu. In single events it's only the pause
         * button (the events' "tap" is the screen); in the daily / a decathlon the kayak paddles
         * with it, so there it takes a longer hold. */
        const bool ai_free = !A.daily && !A.deca;
        if (ai_free) {
            A.in.btn_ai = false;
        }
        A.boot_hold = board_btn_ai_down() ? A.boot_hold + dt : 0.0f;
        if (!A.paused && A.boot_hold >= (ai_free || A.ev != EV_KAYAK ? 0.5f : 1.5f)) {
            A.paused = true;
            click();
            audio_set_water_level(0.0f);
        }
        if (A.paused) {
            int it[5];
            const int n = pause_items(it);
            for (int i = 0; i < n; i++) {
                if (!hit(pause_rect(i))) {
                    continue;
                }
                click();
                A.paused = false;
                A.boot_hold = -1.0f;   /* don't re-pause on the same hold */
                switch (it[i]) {
                case PI_RECAL:
                    g_events[A.ev]->recal();
                    audio_tone(660.0f, 990.0f, 120, 0.4f);
                    break;
                case PI_AGAIN:
                    begin_play();          /* straight back to the start line */
                    break;
                case PI_QUIT:
                    go(T.on ? SC_BRACKET : A.nlu > 1 ? SC_MENU : SC_EVENTS);
                    break;
                case PI_SKIP:
                    A.forfeit = true;      /* scores a no-mark: 0 points / a used try */
                    audio_set_water_level(0.0f);
                    finish_event();
                    break;
                default:
                    break;
                }
                break;
            }
            break;
        }
        /* daily TURBO: the whole event runs faster */
        const float edt = (A.daily && A.twist == TWIST_TURBO) ? dt * TURBO_SPEED : dt;
        const bool over = g_events[A.ev]->update(edt, &A.in);
        rewind_record(edt);
        if (over) {
            finish_event();
        }
        break;
    }

    case SC_REPLAY:
        if (!rewind_step(dt) || (A.t > 0.4f && (A.in.tap || A.in.btn_boot || A.in.btn_ai))) {
            go(SC_RESULT);
            A.t = 0.6f;   /* buttons live straight away */
        }
        break;

    case SC_RESULT:
        if (A.t < 0.6f) {
            break;
        }
        if (hit(R_REPLAY) && rewind_available()) {
            click();
            /* races: the final seconds in slow motion; attempts: the best one at full speed */
            rewind_play(rewind_is_best_attempt() ? 1.0f : 0.5f);
            go(SC_REPLAY);
            break;
        }
        if (A.nlu > 1) {
            /* hot seat: next athlete, or the standings after the last one */
            if (hit(R_RIGHT) || A.in.btn_ai) {
                click();
                if (A.turn + 1 < A.nlu) {
                    A.turn++;
                    go(SC_INTRO);
                    audio_play_pitch(SND_BELL, 0.4f, 1.0f);
                } else {
                    open_standings();
                }
            } else if (hit(R_LEFT)) {
                click();
                A.deca = false;
                go(T.on ? SC_BRACKET : SC_MENU);   /* a knockout match can be replayed later */
            }
        } else if (A.deca) {
            if (hit(R_RIGHT) || A.in.btn_ai) {
                click();
                const int nx = next_event(A.ev);
                if (nx >= 0) {
                    start_event(nx);
                } else {
                    deca_finish();
                }
            } else if (hit(R_LEFT)) {
                click();
                A.deca = false;
                go(SC_MENU);
            }
        } else if (A.daily) {
            if (hit(R_LEFT) && daily_tries_left(my_slot()) > 0) {
                click();
                start_event(A.ev);
            } else if (hit(R_RIGHT) || A.in.btn_boot) {
                click();
                go(SC_DAILY);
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

    case SC_STANDINGS:
        if (A.t < 0.6f) {
            break;
        }
        if (T.on && T.match >= 0) {
            if (hit((rect_t){140, 404, 200, 52}) || A.in.btn_ai || A.in.btn_boot) {
                click();
                T.node[T.match] = A.lu[A.order[0]];   /* the winner goes through */
                T.match = -1;
                if (t_next() < 0 && T.node[0] >= 0) {
                    /* that was the final */
                    A.nlu = 1;
                    A.lu[0] = T.node[0];
                    A.turn = 0;
                    trophy_award(T.node[0], TR_CHAMPION);
                    go(SC_CHAMPION);
                    audio_play(SND_CHEER, 0.6f);
                    play_my_anthem(0.6f);
                } else {
                    go(SC_BRACKET);
                }
            }
            break;
        }
        if (A.deca) {
            if (hit((rect_t){250, 404, 190, 52}) || A.in.btn_ai) {
                click();
                const int nx = next_event(A.ev);
                if (nx >= 0) {
                    start_event(nx);
                } else {
                    deca_finish();
                }
            } else if (hit((rect_t){40, 404, 190, 52})) {
                click();
                A.deca = false;
                go(SC_MENU);
            }
        } else if (hit((rect_t){40, 404, 190, 52})) {
            click();
            start_event(A.ev);   /* everyone again */
        } else if (hit((rect_t){250, 404, 190, 52}) || A.in.btn_boot) {
            click();
            go(SC_EVENTS);
        }
        break;

    case SC_LINEUP:
        for (int i = 0; i < PLAYER_MAX; i++) {
            if (!hit(athlete_card(i)) || !player_get(i)->name[0]) {
                continue;
            }
            const int pos = lineup_pos(i);
            if (pos >= 0) {             /* out (the others move up) */
                for (int k = pos; k < A.nlu - 1; k++) {
                    A.lu[k] = A.lu[k + 1];
                }
                A.nlu--;
                audio_tone(600.0f, 380.0f, 60, 0.35f);
            } else if (A.nlu < LU_MAX) { /* in, next in turn order */
                A.lu[A.nlu++] = i;
                audio_play_pitch(SND_BELL, 0.4f, 1.0f + 0.12f * A.nlu);
            } else {
                audio_tone(220.0f, 200.0f, 120, 0.4f);   /* full */
            }
            board_vibrate(15);
        }
        if (hit((rect_t){250, 404, 190, 52}) && A.nlu > 0) {
            click();
            begin_session();
        } else if (hit((rect_t){40, 404, 190, 52}) || A.in.btn_boot) {
            click();
            go(SC_MENU);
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
        if (hit((rect_t){170, 418, 140, 48})) {
            click();
            A.confirm_reset = false;
            A.qr_back = SC_RECORDS;
            go(SC_QR);
        } else if (hit((rect_t){24, 418, 140, 48})) {
            click();
            if (A.confirm_reset) {
                scores_clear_all();
                for (int i = 0; i < PLAYER_MAX; i++) {
                    ghost_forget_slot(i);   /* a fresh start: no old PB ghosts either */
                }
                A.confirm_reset = false;
                audio_tone(300.0f, 150.0f, 200, 0.5f);
            } else {
                A.confirm_reset = true;
            }
        } else if (hit((rect_t){316, 418, 140, 48}) || A.in.btn_boot) {
            click();
            go(SC_MENU);
        }
        break;

    case SC_PLAYERS:
        for (int i = 0; i < PLAYER_MAX; i++) {
            const rect_t r = athlete_card(i);
            const player_t *p = player_get(i);
            const rect_t del = card_del(r);
            const rect_t edit = card_edit(r);
            if (!p->name[0]) {
                if (hit(r)) {
                    click();
                    open_editor(i);
                }
            } else if (hit(del)) {
                click();
                if (A.confirm_del == i) {
                    player_delete(i);
                    ghost_forget_slot(i);
                    A.confirm_del = -1;
                    audio_tone(300.0f, 150.0f, 200, 0.5f);
                } else {
                    A.confirm_del = i;
                }
            } else if (hit(edit)) {
                click();
                open_editor(i);
            } else if (hit(r)) {
                /* pick and go: straight back to the start screen */
                click();
                player_set_active(i);
                A.confirm_del = -1;
                A.chip_flash = 1.0f;
                A.chip_dir = 0;
                A.rib.init = false;
                audio_play_pitch(SND_BELL, 0.4f, 1.3f);
                go(SC_MENU);
                break;
            }
        }
        if (hit((rect_t){170, 404, 140, 48}) || A.in.btn_boot) {
            click();
            go(SC_MENU);
        }
        break;

    case SC_NAME: {
        const int len = (int)strlen(A.edit_name);
        for (int i = 0; i < NKEYS + 2; i++) {
            if (!hit(key_rect(i))) {
                continue;
            }
            if (i == NKEYS + 1) {                       /* DEL */
                if (len > 0) {
                    A.edit_name[len - 1] = 0;
                    audio_tone(500.0f, 300.0f, 50, 0.35f);
                }
            } else if (len < PLAYER_NAME_LEN && (i < NKEYS || len > 0)) {   /* no leading space */
                A.edit_name[len] = i < NKEYS ? s_keys[i] : ' ';
                A.edit_name[len + 1] = 0;
                audio_tone(600.0f + 40.0f * (i % 13), 900.0f + 40.0f * (i % 13), 35, 0.3f);
            }
            board_vibrate(10);
        }
        if (hit((rect_t){40, 404, 190, 52}) || A.in.btn_boot) {
            click();
            go(player_active() ? SC_PLAYERS : SC_MENU);
        } else if ((hit((rect_t){250, 404, 190, 52}) || A.in.btn_ai) && len > 0) {
            /* trim a trailing space */
            if (A.edit_name[len - 1] == ' ') {
                A.edit_name[len - 1] = 0;
            }
            click();
            go(SC_COUNTRY);
            A.tilt0 = motion_roll();
        }
        break;
    }

    case SC_COUNTRY: {
        /* tilt left / right to spin the flags; tilt further to spin faster */
        const float tilt = -(motion_roll() - A.tilt0);   /* + = tilted right */
        A.tilt_rep -= dt;
        if (fabsf(tilt) > 0.22f && A.tilt_rep <= 0.0f) {
            carousel_step(tilt > 0.0f ? 1 : -1);
            A.tilt_rep = fabsf(tilt) > 0.45f ? 0.16f : 0.38f;
        } else if (fabsf(tilt) < 0.12f) {
            A.tilt_rep = 0.0f;
        }
        if (hit((rect_t){0, 70, 110, 200})) {
            carousel_step(-1);
        } else if (hit((rect_t){370, 70, 110, 200})) {
            carousel_step(1);
        }
        A.car_pos += (A.edit_country - A.car_pos) * fminf(1.0f, dt * 12.0f);
        A.car_rest += dt;
        if (A.car_rest > 0.6f && A.car_rest - dt <= 0.6f) {
            music_release();
            country_anthem_play(A.edit_country, 0.45f);   /* preview */
        }
        if (hit((rect_t){40, 404, 190, 52}) || A.in.btn_boot) {
            click();
            go(SC_NAME);
        } else if (hit((rect_t){250, 404, 190, 52}) || A.in.btn_ai) {
            player_save(A.edit_slot, A.edit_name, (uint8_t)A.edit_country);
            ESP_LOGI(TAG, "athlete %d: %s (%s)", A.edit_slot, A.edit_name, g_countries[A.edit_country].ioc);
            start_card();
        }
        break;
    }

    case SC_CARD:
        for (int i = 0; i < 40; i++) {
            A.conf[i].vy += 520.0f * dt;
            A.conf[i].vx *= expf(-dt * 1.5f);
            A.conf[i].x += A.conf[i].vx * dt;
            A.conf[i].y += A.conf[i].vy * dt;
            A.conf[i].rot += dt * 8.0f;
        }
        if (A.t > 1.2f && (hit((rect_t){140, 410, 200, 52}) || A.in.btn_ai || A.in.btn_boot)) {
            click();
            go(SC_MENU);
        }
        break;

    case SC_SETTINGS:
        for (int i = 0; i < SET_ROWS; i++) {
            if (!hit(set_row(i))) {
                continue;
            }
            click();
            switch (i) {
            case SET_SOUND:
                audio_enable(!audio_enabled());
                kayak_save_prefs();
                break;
            case SET_MUSIC: {
                music_enable(!music_enabled());
                nvs_handle_t h;
                if (nvs_open("deca", NVS_READWRITE, &h) == ESP_OK) {
                    nvs_set_u8(h, "music", music_enabled());
                    nvs_commit(h);
                    nvs_close(h);
                }
                break;
            }
            case SET_BUZZ:
                board_haptics_enable(!board_haptics_enabled());
                kayak_save_prefs();
                board_vibrate(60);
                break;
            case SET_SCREEN:
                A.bright = (A.bright + 1) % 3;
                bright_apply(true);
                break;
            case SET_ONLINE:
                online_ack();
                go(SC_ONLINE);
                break;
            case SET_QR:
                A.qr_back = SC_SETTINGS;
                go(SC_QR);
                break;
            case SET_ABOUT:
                go(SC_ABOUT);
                break;
            default:
                break;
            }
        }
        if (A.sc == SC_SETTINGS && (hit(R_BACK_LOW) || A.in.btn_boot)) {
            click();
            go(SC_MENU);
        }
        break;

    case SC_PHOTO:
        if (A.t > 3.0f || (A.t > 0.8f && (A.in.tap || A.in.btn_ai || A.in.btn_boot))) {
            go(SC_RESULT);
            A.t = 0.6f;
        }
        break;

    case SC_TSETUP:
        for (int i = 0; i < PLAYER_MAX; i++) {
            if (!hit(athlete_card(i)) || !player_get(i)->name[0]) {
                continue;
            }
            int pos = -1;
            for (int k = 0; k < T.n; k++) {
                if (T.seed[k] == i) {
                    pos = k;
                }
            }
            if (pos >= 0) {
                for (int k = pos; k < T.n - 1; k++) {
                    T.seed[k] = T.seed[k + 1];
                }
                T.n--;
                audio_tone(600.0f, 380.0f, 60, 0.35f);
            } else if (T.n < PLAYER_MAX) {
                T.seed[T.n++] = (int8_t)i;
                audio_play_pitch(SND_BELL, 0.4f, 1.0f + 0.08f * T.n);
            }
            board_vibrate(15);
        }
        if (hit((rect_t){150, 404, 180, 52})) {
            click();
            /* RANDOM, then each event */
            do {
                T.ev_mode = T.ev_mode + 1 >= EV_COUNT ? -1 : T.ev_mode + 1;
            } while (T.ev_mode >= 0 && !g_events[T.ev_mode]);
        } else if (hit((rect_t){336, 404, 120, 52}) && T.n >= 2) {
            click();
            T.on = true;
            t_build();
            go(SC_BRACKET);
            audio_play(SND_WHISTLE, 0.5f);
        } else if (hit((rect_t){24, 404, 120, 52}) || A.in.btn_boot) {
            click();
            go(SC_MENU);
        }
        break;

    case SC_BRACKET:
        if (hit((rect_t){316, 404, 140, 52}) || A.in.btn_ai) {
            click();
            t_play();
        } else if (hit((rect_t){24, 404, 140, 52}) || A.in.btn_boot) {
            click();
            T.on = false;
            go(SC_MENU);
        }
        break;

    case SC_CHAMPION:
        if (A.t > 1.5f && (hit((rect_t){140, 404, 200, 52}) || A.in.btn_boot)) {
            click();
            T.on = false;
            go(SC_MENU);
        }
        break;

    case SC_TROPHY: {
        const int pages = 1 + (TR_COUNT + 5) / 6;
        if (hit((rect_t){24, 404, 100, 52})) {
            click();
            A.troom_page = (A.troom_page + pages - 1) % pages;
        } else if (hit((rect_t){356, 404, 100, 52})) {
            click();
            A.troom_page = (A.troom_page + 1) % pages;
        } else if (hit((rect_t){140, 404, 200, 52}) || A.in.btn_boot) {
            click();
            go(SC_MENU);
        } else if (A.troom_page == 0) {
            for (int g = 0; g < GEAR_COUNT; g++) {
                if (hit((rect_t){24, 64 + g * 48, 432, 44}) && gear_unlocked(player_active_index(), (gear_id_t)g)) {
                    click();
                    gear_toggle(player_active_index(), (gear_id_t)g);
                    A.rib.init = false;
                }
            }
            if (hit((rect_t){24, 64 + GEAR_COUNT * 48, 432, 44})) {
                click();
                dance_next(player_active_index());
            }
        }
        break;
    }

    case SC_DAILY: {
        online_daily_t dc;
        const bool have = online_daily(&dc);
        if (hit((rect_t){250, 404, 190, 52})) {
            if (!have) {
                click();
                online_ack();
                go(SC_ONLINE);
            } else if (player_active() && daily_tries_left(player_active_index()) > 0) {
                click();
                A.nlu = 0;
                A.deca = false;
                A.daily = true;
                A.twist = dc.twist;
                start_event(dc.ev);
            }
        } else if (hit((rect_t){40, 404, 190, 52}) || A.in.btn_boot) {
            click();
            A.daily = false;
            go(SC_MENU);
        }
        break;
    }

    case SC_ABOUT:
        if (hit(R_BACK_LOW) || A.in.btn_boot) {
            click();
            go(SC_SETTINGS);
        }
        break;

    case SC_QR:
        if (hit(R_BACK_LOW) || A.in.btn_boot) {
            click();
            go(A.qr_back);
        }
        break;

    case SC_ONLINE: {
        const bool busy = online_state() == ON_BUSY;
        if (hit((rect_t){40, 196, 190, 52}) && !busy) {
            click();
            online_ack();
            online_scan();
            go(SC_WIFI_LIST);
        } else if (hit((rect_t){250, 196, 190, 52})) {
            click();
            if (busy) {
                online_cancel();
            } else {
                online_ack();
                online_sync();
            }
        } else if (hit((rect_t){100, 334, 280, 48}) && !busy && online_update_available()) {
            click();
            online_ack();
            online_update();
        } else if ((hit((rect_t){170, 404, 140, 48}) || A.in.btn_boot) && !busy) {
            click();
            online_ack();
            go(SC_SETTINGS);
        }
        /* a sync that just finished: little jingle */
        static online_state_t last = ON_IDLE;
        const online_state_t st = online_state();
        if (st != last && st == ON_OK) {
            audio_play_pitch(SND_BELL, 0.5f, 1.2f);
        } else if (st != last && st == ON_FAIL) {
            audio_tone(300.0f, 180.0f, 160, 0.4f);
        }
        last = st;
        break;
    }

    case SC_WIFI_LIST:
        if (online_state() != ON_BUSY) {
            for (int i = 0; i < online_scan_count() && i < 7; i++) {
                if (hit((rect_t){30, 64 + i * 46, 420, 42})) {
                    click();
                    const wifi_ap_t *ap = online_scan_ap(i);
                    snprintf(A.wifi_ssid, sizeof(A.wifi_ssid), "%s", ap->ssid);
                    if (ap->open) {
                        online_set_wifi(A.wifi_ssid, "");
                        go(SC_ONLINE);
                    } else {
                        A.wifi_pass[0] = 0;
                        A.kb_page = 0;
                        A.show_pass = false;
                        go(SC_WIFI_PASS);
                    }
                }
            }
            if (hit((rect_t){40, 404, 190, 48})) {
                click();
                online_ack();
                online_scan();
            }
        }
        if (hit((rect_t){250, 404, 190, 48}) || A.in.btn_boot) {
            click();
            online_cancel();
            go(SC_ONLINE);
        }
        break;

    case SC_WIFI_PASS: {
        const char *keys = s_kb[A.kb_page];
        const int nkeys = (int)strlen(keys);
        for (int i = 0; i < nkeys && i < 40; i++) {
            if (hit(kb_key(i))) {
                kb_type(A.wifi_pass, 64, keys[i]);
                audio_tone(700.0f + 20.0f * (i % 10), 900.0f, 30, 0.25f);
                board_vibrate(8);
            }
        }
        if (hit(kb_fn(0))) {
            click();
            A.kb_page = (A.kb_page + 1) % 3;
        } else if (hit(kb_fn(1))) {
            kb_type(A.wifi_pass, 64, ' ');
            board_vibrate(8);
        } else if (hit(kb_fn(2))) {
            const int len = (int)strlen(A.wifi_pass);
            if (len) {
                A.wifi_pass[len - 1] = 0;
            }
            audio_tone(500.0f, 300.0f, 40, 0.3f);
        } else if (hit(kb_fn(3))) {
            A.show_pass = !A.show_pass;
        } else if (hit(kb_fn(4))) {
            click();
            online_set_wifi(A.wifi_ssid, A.wifi_pass);
            go(SC_ONLINE);
        } else if (hit((rect_t){400, 10, 70, 40}) || A.in.btn_boot) {
            click();
            go(SC_WIFI_LIST);
        }
        break;
    }
    }
}

/* ---------- scenes: render ---------- */

static void render_menu(void)
{
    char buf[40];
    background();
    gfx_text_c(240, 36, "STICKMAN", 6, C_YELLOW);
    gfx_text_c(240, 94, "DECATHLON", 5, C_WHITE);
    /* athlete chip: flag + name, tap to change */
    const player_t *act = player_active();
    gfx_fill_rect(R_CHIP.x, R_CHIP.y, R_CHIP.w, R_CHIP.h, C_DARK);
    gfx_fill_rect(R_CHIP.x, R_CHIP.y + R_CHIP.h - 2, R_CHIP.w, 2, act ? my_jersey() : C_CYAN);
    if (act) {
        /* a quick switch slides the new name in from the arrow's side */
        const float f = A.chip_flash;
        const int slide = (int)(A.chip_dir * 24.0f * f * f);
        if (f > 0.0f) {
            gfx_fill_rect_alpha(R_CHIP.x, R_CHIP.y, R_CHIP.w, R_CHIP.h, my_jersey(), (uint8_t)(90.0f * f));
        }
        flag_draw(act->country, R_CHIP.x + 8 + slide, R_CHIP.y + 6, 42, 28, 1.5f, A.t * 5.0f);
        gfx_text(R_CHIP.x + 60 + slide, R_CHIP.y + 8, act->name, 3, C_WHITE);
        gfx_text(R_CHIP.x + R_CHIP.w - 22, R_CHIP.y + 13, ">", 2, C_CYAN);   /* tap: athletes */
        if (athlete_count() > 1) {
            /* the arrows: one tap = next athlete */
            for (int s = 0; s < 2; s++) {
                const rect_t r = s ? R_CHIP_NEXT : R_CHIP_PREV;
                const bool lit = f > 0.0f && A.chip_dir == (s ? 1 : -1);
                gfx_fill_rect(r.x, r.y, r.w, r.h, C_DARK);
                gfx_fill_rect(r.x, r.y + r.h - 2, r.w, 2, lit ? C_WHITE : C_CYAN);
                const float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f - 1.0f;
                const float d = s ? 1.0f : -1.0f;
                const float xs[4] = {cx - 7 * d, cx + 8 * d, cx - 7 * d, cx - 7 * d};
                const float ys[4] = {cy - 11, cy, cy + 11, cy + 11};
                gfx_fill_quad(xs, ys, lit ? C_WHITE : C_YELLOW);
            }
        }
    } else if (((int)(A.t * 2.0f) & 1) == 0) {
        gfx_text_c(240, R_CHIP.y + 13, "TAP TO SIGN UP", 2, C_YELLOW);
    }
    button(R_DECA, "DECATHLON", true, C_YELLOW);
    button(R_EVENTS, "EVENTS", false, C_CYAN);
    button(R_KO, "KNOCKOUT", false, C_ORANGE);
    button(R_RECORDS, "RECORDS", false, C_CYAN);
    button(R_TROPHY, "TROPHIES", false, C_GOLD);
    button(R_SETTINGS, "SETTINGS", false, C_CYAN);
    {
        /* today's challenge, straight from the start screen */
        online_daily_t dc;
        if (online_daily(&dc)) {
            snprintf(buf, sizeof(buf), "DAILY: %s%s%s", s_ev_names[dc.ev], dc.twist ? " " : "", s_twist_short[dc.twist]);
        } else {
            snprintf(buf, sizeof(buf), "DAILY CHALLENGE");
        }
        const bool fresh = online_daily(&dc) && daily_tries_left(player_active_index()) > 0;
        button(R_DAILY, buf, fresh, C_GOLD);
    }
    if (online_update_available() && ((int)(A.t * 2.0f) & 1) == 0) {
        /* a newer version is on the website */
        const int bx = R_SETTINGS.x + R_SETTINGS.w - 70, by = R_SETTINGS.y - 10;
        gfx_fill_rect(bx, by, 76, 18, C_GOLD);
        gfx_text(bx + 4, by + 2, "UPDATE!", 2, C_BLACK);
    }
    const score_table_t *t = scores_get(EV_COUNT);
    if (t->n) {
        snprintf(buf, sizeof(buf), "BEST DECA %ld", (long)t->e[0].pts);
        gfx_text(10, 9, buf, 2, C_GOLD);   /* top-left, opposite the battery */
    }
    /* the jogger's own running lane */
    gfx_fill_rect(0, MASCOT_Y + 4, LCD_W, LCD_H - MASCOT_Y - 4, RGB(196, 84, 60));
    gfx_fill_rect(0, MASCOT_Y + 4, LCD_W, 2, RGB(240, 240, 240));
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
        gfx_text(r.x + 12, r.y + 6, buf, 2, ok ? C_WHITE : C_GREY);
        format_best(i, buf, sizeof(buf));
        gfx_text(r.x + 12, r.y + 26, buf, 2, ok ? C_GOLD : C_GREY);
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
    if (A.nlu > 1) {
        /* hot seat: whose turn, with their flag either side */
        snprintf(buf, sizeof(buf), A.deca ? "EVENT %d OF 10 - %s" : "EVENT %d - %s", A.ev + 1, my_name());
        gfx_text_c(240, 42, buf, 2, C_GOLD);
        flag_draw(my_country(), 34, 36, 36, 24, 1.5f, A.t * 6.0f);
        flag_draw(my_country(), 410, 36, 36, 24, 1.5f, A.t * 6.0f + 1.0f);
    } else if (A.daily) {
        static const char *const tw[3] = {"", " - TURBO!", " - MIRROR!"};
        snprintf(buf, sizeof(buf), "DAILY TRY %d/%d%s", DAILY_TRIES - daily_tries_left(my_slot()) + 1, DAILY_TRIES,
                 tw[A.twist]);
        gfx_text_c(240, 42, buf, 2, A.twist ? C_ORANGE : C_GOLD);
    } else {
        snprintf(buf, sizeof(buf), A.deca ? "DECATHLON - EVENT %d OF 10" : "EVENT %d", A.ev + 1);
        gfx_text_c(240, 42, buf, 2, C_CYAN);
    }
    gfx_text_c(240, 72, ev->name, 4, C_WHITE);
    gfx_text_c(240, 106, A.ev == EV_KAYAK && (A.daily || A.deca) ? "HOLD AI BUTTON LONG = PAUSE" : "HOLD AI BUTTON = PAUSE",
               2, C_GREY);
    if (outdoor(A.ev) && !A.daily) {
        char wx[40];
        if (A.rain) {
            snprintf(wx, sizeof(wx), "RAIN - WET TRACK  %+.1f M/S", A.wind);
        } else if (fabsf(A.wind) < 0.6f) {
            snprintf(wx, sizeof(wx), "CALM  %+.1f M/S", A.wind);
        } else {
            snprintf(wx, sizeof(wx), "%s %+.1f M/S", A.wind > 0.0f ? "TAILWIND" : "HEADWIND", A.wind);
        }
        gfx_text_c(240, 286, wx, 2, A.rain ? C_CYAN : A.wind > 2.0f ? C_ORANGE : C_WHITE);
    }
    for (int i = 0; i < 4 && ev->how[i]; i++) {
        gfx_text_c(240, 132 + i * 26, ev->how[i], 2, C_WHITE);
    }
    char line[56];
    /* who are you up against? */
    for (int i = 0; i < OPP_COUNT; i++) {
        const rect_t r = opp_btn(i);
        const bool on = A.opp == i;
        gfx_fill_rect(r.x, r.y, r.w, r.h, on ? C_GOLD : C_DARK);
        gfx_text_c(r.x + r.w / 2, r.y + 8, i == OPP_REGION ? "REGION" : s_opp_names[i], 2, on ? C_BLACK : C_WHITE);
    }
    if (A.opp == OPP_PB) {
        format_best(A.ev, buf, sizeof(buf));
        snprintf(line, sizeof(line), "YOUR RECORD %s", buf);
        gfx_text_c(240, 266, line, 2, C_GOLD);
    } else {
        char who[24] = "";
        const float rec = online_record(ev, A.opp, my_cc(), who, sizeof(who));
        const char *scope = A.opp == OPP_WORLD ? "WORLD" : A.opp == OPP_NATION
                            ? (my_country() < g_country_count ? g_countries[my_country()].name : "NATION")
                            : online_region_name(my_cc());
        if (rec > 0.0f) {
            event_format(ev, rec, buf, sizeof(buf));
            snprintf(line, sizeof(line), "%s %s  %s", scope, buf, who);
            gfx_text_c(240, 266, line, 2, C_GOLD);
        } else {
            snprintf(line, sizeof(line), online_have_cache() ? "NO %s RECORD YET" : "SYNC ONLINE FIRST", scope);
            gfx_text_c(240, 266, line, 2, C_GREY);
        }
    }
    if (A.deca) {
        int tot = 0;
        for (int i = 0; i < EV_COUNT; i++) {
            tot += A.deca_pts[A.turn][i];
        }
        if (A.nlu > 1) {
            snprintf(line, sizeof(line), "%s - %d PTS SO FAR", my_name(), tot);
        } else {
            snprintf(line, sizeof(line), "TOTAL SO FAR %d PTS", tot);
        }
        gfx_text_c(240, 286, line, 2, C_YELLOW);
    } else if (A.nlu > 1) {
        snprintf(line, sizeof(line), "PLAYER %d OF %d - PASS THE BOARD!", A.turn + 1, A.nlu);
        gfx_text_c(240, 286, line, 2, C_YELLOW);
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
    if (A.wind_assisted) {
        snprintf(buf, sizeof(buf), "WIND ASSISTED %+.1f - NO RECORD", arena_wind());
        gfx_text_c(240, 140, buf, 2, C_ORANGE);
    }
    if (A.place > 0) {
        /* medal badge */
        static const char *const pl[4] = {"1ST", "2ND", "3RD", "4TH"};
        const uint16_t mc = A.place == 1 ? C_GOLD : A.place == 2 ? RGB(200, 205, 215) : A.place == 3 ? RGB(205, 127, 50) : C_GREY;
        gfx_fill_circle(78, 92, 32, C_BLACK);
        gfx_fill_circle(78, 92, 29, mc);
        gfx_text_c(78, 84, pl[A.place < 4 ? A.place - 1 : 3], 2, C_BLACK);
    }
    if (my_country() < g_country_count) {
        flag_draw(my_country(), 360, 64, 78, 52, A.anthem ? 4.0f : 0.0f, A.t * 6.0f);
    }
    if (A.nlu > 1) {
        gfx_text_c(399, 122, my_name(), 2, C_WHITE);
    }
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
        if (t->e[i].country < g_country_count) {
            flag_draw(t->e[i].country, 46, 180 + i * 24, 24, 16, 0.0f, 0.0f);
        }
    }
    if (A.nlu > 1) {
        button(R_LEFT, "QUIT", false, C_GREY);
        if (A.turn + 1 < A.nlu) {
            const player_t *nx = lu_player(A.turn + 1);
            snprintf(buf, sizeof(buf), "%s >", nx ? nx->name : "NEXT");
            button(R_RIGHT, buf, true, C_GREEN);
        } else {
            button(R_RIGHT, "STANDINGS", true, C_GREEN);
        }
    } else if (A.deca) {
        button(R_LEFT, "QUIT", false, C_GREY);
        button(R_RIGHT, next_event(A.ev) >= 0 ? "NEXT EVENT" : "FINISH", true, C_GREEN);
    } else if (A.daily) {
        const int left = daily_tries_left(my_slot());
        snprintf(buf, sizeof(buf), left ? "TRY %d/%d" : "NO TRIES", DAILY_TRIES - left + 1, DAILY_TRIES);
        button(R_LEFT, buf, false, left ? C_CYAN : C_GREY);
        button(R_RIGHT, "DAILY", true, C_GOLD);
        const float best = daily_best(my_slot());
        if (best >= 0.0f) {
            char pb[24];
            event_format(ev, best, pb, sizeof(pb));
            snprintf(buf, sizeof(buf), "BEST TODAY %s", pb);
            gfx_text_c(240, 286, buf, 2, C_GOLD);
        }
    } else {
        button(R_LEFT, "RETRY", false, C_CYAN);
        button(R_RIGHT, "EVENTS", true, C_GREEN);
    }
    if (rewind_available()) {
        button(R_REPLAY, rewind_is_best_attempt() ? "BEST REPLAY" : "REPLAY", false, C_YELLOW);
    }
}

static void render_replay(void)
{
    g_events[A.ev]->render();
    /* broadcast-style overlay: REC dot, label, progress */
    if (arena_rows(440, 480)) {
        gfx_fill_rect_alpha(0, 444, LCD_W, 36, C_BLACK, 150);
        if (((int)(A.t * 2.0f) & 1) == 0) {
            gfx_fill_circle(30, 462, 7, C_RED);
        }
        gfx_text(46, 455, rewind_is_best_attempt() ? "BEST ATTEMPT" : "REPLAY", 2, C_WHITE);
        gfx_fill_rect(250, 458, 200, 8, C_DARK);
        gfx_fill_rect(250, 458, (int)(200 * rewind_progress()), 8, C_YELLOW);
    }
}

static uint16_t medal_colour(int place)
{
    return place == 1 ? C_GOLD : place == 2 ? RGB(200, 205, 215) : place == 3 ? RGB(205, 127, 50) : C_GREY;
}

static void medal(int x, int y, int r, int place)
{
    char b[4];
    snprintf(b, sizeof(b), "%d", place);
    gfx_fill_circle(x, y, r + 2, C_BLACK);
    gfx_fill_circle(x, y, r, medal_colour(place));
    gfx_text_c(x, y - 7, b, 2, C_BLACK);
}

/* an athlete standing on the podium, in national colours */
static void podium_athlete(int lu_i, int x, int y_feet, bool winner)
{
    uint16_t body, band;
    colours_of(lu_country(lu_i), &body, &band);
    stick_pose_t p;
    if (winner) {
        stick_pose_dance(&p, dance_of(A.lu[lu_i]), A.t);
    } else {
        stick_pose_stand(&p);
        p.sh[0] = p.sh[1] = 0.25f + 0.08f * sinf(A.t * 2.0f + lu_i);   /* a little applause sway */
    }
    stick_shadow(x, y_feet, 0.7f);
    stick_style(band, NULL);
    stick_draw(x, y_feet, 0.7f, &p, body, C_WHITE);
}

static void render_standings(void)
{
    char buf[48], perf[24];
    const event_def_t *ev = g_events[A.ev];
    background();
    gfx_fill_rect(24, 12, 432, 380, C_PANEL);
    gfx_fill_rect(24, 12, 432, 4, C_GOLD);
    gfx_text_c(240, 24, ev->name, 3, C_WHITE);
    /* the winner, flag flying */
    const int w = A.order[0];
    const player_t *wp = lu_player(w);
    flag_draw(lu_country(w), 44, 62, 120, 80, A.anthem ? 5.0f : 2.0f, A.t * 6.0f);
    gfx_text(184, 70, "WINNER", 2, C_GOLD);
    gfx_text(184, 94, wp ? wp->name : "?", 4, C_WHITE);
    snprintf(buf, sizeof(buf), "+%d PTS", A.ev_pts[w]);
    gfx_text(184, 128, buf, 2, C_GREEN);
    for (int k = 0; k < A.nlu; k++) {
        const int i = A.order[k];
        const player_t *p = lu_player(i);
        const int y = 166 + k * 54;
        gfx_fill_rect(36, y, 408, 48, k == 0 ? RGB(40, 60, 110) : C_DARK);
        medal(62, y + 24, 16, k + 1);
        flag_draw(lu_country(i), 88, y + 10, 42, 28, 0.0f, 0.0f);
        gfx_text(140, y + 8, p ? p->name : "?", 2, C_WHITE);
        event_format(ev, A.ev_perf[i], perf, sizeof(perf));
        gfx_text(140, y + 28, perf, 2, A.ev_perf[i] < 0.0f ? C_RED : C_CYAN);
        snprintf(buf, sizeof(buf), "%d", A.ev_pts[i]);
        gfx_text(432 - gfx_text_width(buf, 3), y + 6, buf, 3, C_YELLOW);
        if (A.deca) {
            int tot = 0;
            for (int e = 0; e < EV_COUNT; e++) {
                tot += A.deca_pts[i][e];
            }
            snprintf(buf, sizeof(buf), "TOTAL %d", tot);
            gfx_text(432 - gfx_text_width(buf, 2), y + 31, buf, 2, C_GREY);
        }
    }
    if (T.on && T.match >= 0) {
        const player_t *wp2 = lu_player(A.order[0]);
        snprintf(buf, sizeof(buf), "%s GOES THROUGH!", wp2 ? wp2->name : "?");
        gfx_text_c(240, 380, buf, 2, C_GOLD);
        button((rect_t){140, 404, 200, 52}, T.node[0] == -2 && t_is_final(T.match) ? "CHAMPION >" : "BRACKET >", true, C_ORANGE);
    } else if (A.deca) {
        button((rect_t){40, 404, 190, 52}, "QUIT", false, C_GREY);
        button((rect_t){250, 404, 190, 52}, next_event(A.ev) >= 0 ? "NEXT EVENT" : "FINISH", true, C_GREEN);
    } else {
        button((rect_t){40, 404, 190, 52}, "AGAIN", false, C_CYAN);
        button((rect_t){250, 404, 190, 52}, "EVENTS", true, C_GREEN);
    }
}

/* decathlon over with 2+ athletes: podium + final table */
static void render_podium(void)
{
    char buf[48];
    background();
    gfx_fill_rect(24, 12, 432, 380, C_PANEL);
    gfx_fill_rect(24, 12, 432, 4, C_GOLD);
    gfx_text_c(240, 24, "DECATHLON CHAMPION", 3, C_GOLD);
    /* blocks: 1st centre, 2nd left, 3rd right */
    static const int bx[3] = {190, 70, 310}, bh[3] = {96, 66, 44};
    const int base = 282;
    for (int k = 0; k < 3 && k < A.nlu; k++) {
        const int i = A.order[k];
        const int x = bx[k], top = base - bh[k];
        gfx_fill_rect(x, top, 100, bh[k], k == 0 ? RGB(70, 90, 150) : RGB(50, 66, 112));
        gfx_fill_rect(x, top, 100, 3, medal_colour(k + 1));
        flag_draw(lu_country(i), x + 26, top + 8, 48, 32, k == 0 && A.anthem ? 3.0f : 0.0f, A.t * 6.0f);
        snprintf(buf, sizeof(buf), "%d", k + 1);
        if (bh[k] > 50) {
            gfx_text_c(x + 50, top + 46, buf, 2, medal_colour(k + 1));
        }
        podium_athlete(i, x + 50, top, k == 0);
    }
    for (int k = 0; k < A.nlu; k++) {
        const int i = A.order[k];
        const player_t *p = lu_player(i);
        const int y = 292 + k * 24;
        flag_draw(lu_country(i), 48, y, 24, 16, 0.0f, 0.0f);
        snprintf(buf, sizeof(buf), "%d. %-8s %5d PTS", k + 1, p ? p->name : "?", A.deca_total[i]);
        gfx_text(82, y, buf, 2, k == 0 ? C_GOLD : C_WHITE);
        if (A.deca_rank[i] == 0) {
            gfx_text(384, y, "BEST!", 2, C_GOLD);
        }
    }
    button((rect_t){170, 404, 140, 48}, "MENU", true, C_GREEN);
}

static void render_summary(void)
{
    char buf[48];
    if (A.nlu > 1) {
        render_podium();
        return;
    }
    background();
    gfx_fill_rect(24, 12, 432, 380, C_PANEL);
    gfx_fill_rect(24, 12, 432, 4, C_GOLD);
    gfx_text_c(240, 24, "DECATHLON DONE", 3, C_GOLD);
    for (int i = 0; i < EV_COUNT; i++) {
        if (A.deca_done[i]) {
            snprintf(buf, sizeof(buf), "%-14s %5d", s_ev_names[i], A.deca_pts[0][i]);
        } else {
            snprintf(buf, sizeof(buf), "%-14s    --", s_ev_names[i]);
        }
        gfx_text(52, 60 + i * 24, buf, 2, A.deca_done[i] ? C_WHITE : C_GREY);
    }
    snprintf(buf, sizeof(buf), "TOTAL %d", A.deca_total[0]);
    gfx_text_c(240, 312, buf, 4, C_YELLOW);
    if (A.deca_rank[0] == 0) {
        gfx_text_c(240, 352, "NEW BEST DECATHLON!", 2, C_GOLD);
    } else {
        gfx_text_c(240, 352, "WHAT A WORKOUT!", 2, C_CYAN);
    }
    stick_pose_t p;
    stick_pose_celebrate(&p, A.t);
    stick_shadow(400, 436, 0.8f);
    stick_draw(400, 436, 0.8f, &p, my_jersey(), C_WHITE);
    if (my_country() < g_country_count) {
        flag_draw(my_country(), 40, 404, 72, 48, 4.0f, A.t * 6.0f);
    }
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
        const score_table_t *et = scores_get(i);
        if (et->n) {
            if (et->e[0].country < g_country_count) {
                flag_draw(et->e[0].country, 336, 52 + i * 30, 21, 14, 0.0f, 0.0f);
            }
            gfx_text(362, 52 + i * 30, et->e[0].name, 2, C_GREY);
        }
    }
    const score_table_t *t = scores_get(EV_COUNT);
    if (t->n) {
        snprintf(buf, sizeof(buf), "DECATHLON      %ld PTS", (long)t->e[0].pts);
    } else {
        snprintf(buf, sizeof(buf), "DECATHLON      --");
    }
    gfx_text(28, 52 + 10 * 30 + 6, buf, 2, C_GOLD);
    button((rect_t){24, 418, 140, 48}, A.confirm_reset ? "SURE?" : "RESET", A.confirm_reset, C_RED);
    button((rect_t){170, 418, 140, 48}, "ONLINE QR", false, C_CYAN);
    button((rect_t){316, 418, 140, 48}, "BACK", false, C_GREY);
}

/* one settings card: accent edge, label left, value right (+ ">" if it opens a screen) */
static void set_card(int i, const char *label, const char *value, uint16_t accent, uint16_t vcol, bool opens)
{
    const rect_t r = set_row(i);
    gfx_fill_rect(r.x, r.y, r.w, r.h, C_DARK);
    gfx_fill_rect(r.x, r.y, 5, r.h, accent);
    gfx_text(r.x + 18, r.y + (r.h - 14) / 2, label, 2, C_WHITE);
    int right = r.x + r.w - 16;
    if (opens) {
        gfx_text(right - 12, r.y + (r.h - 14) / 2, ">", 2, accent);
        right -= 26;
    }
    if (value && value[0]) {
        gfx_text(right - gfx_text_width(value, 2), r.y + (r.h - 14) / 2, value, 2, vcol);
    }
}

/* ON / OFF switch on the right of a card */
static void set_switch(int i, bool on)
{
    const rect_t r = set_row(i);
    const int w = 64, h = 26, x = r.x + r.w - 16 - w, y = r.y + (r.h - h) / 2;
    gfx_fill_rect(x, y, w, h, on ? C_GREEN : RGB(50, 58, 80));
    gfx_fill_rect(on ? x + w - 24 : x + 2, y + 2, 22, h - 4, C_WHITE);
    gfx_text(on ? x + 8 : x + 28, y + 6, on ? "ON" : "OFF", 2, on ? C_BLACK : C_WHITE);
}

static void render_settings(void)
{
    char buf[48];
    background();
    gfx_text_c(240, 16, "SETTINGS", 4, C_CYAN);

    set_card(SET_SOUND, "SOUND", "", C_GREEN, C_WHITE, false);
    set_switch(SET_SOUND, audio_enabled());
    set_card(SET_MUSIC, "MUSIC", "", C_GREEN, C_WHITE, false);
    set_switch(SET_MUSIC, music_enabled());
    set_card(SET_BUZZ, "BUZZ", "", C_GREEN, C_WHITE, false);
    set_switch(SET_BUZZ, board_haptics_enabled());
    static const char *const bright[3] = {"HIGH", "MEDIUM", "LOW"};
    set_card(SET_SCREEN, "SCREEN", bright[A.bright], C_YELLOW, C_YELLOW, false);

    /* battery: icon + charge, not a button */
    if (A.batt_ok) {
        snprintf(buf, sizeof(buf), "%d%%%s", A.batt.pct, A.batt.charging ? " CHARGING" : "");
        set_card(SET_BATT, "BATTERY", buf, batt_colour(), batt_colour(), false);
        const rect_t r = set_row(SET_BATT);
        batt_icon(r.x + 130, r.y + (r.h - 16) / 2, false);
    } else {
        set_card(SET_BATT, "BATTERY", "NO GAUGE", C_GREY, C_GREY, false);
    }

    /* online: say what's waiting there */
    if (online_update_available()) {
        snprintf(buf, sizeof(buf), "UPDATE %s!", online_update_version());
        set_card(SET_ONLINE, "ONLINE", buf, C_GOLD, ((int)(A.t * 2.0f) & 1) ? C_GOLD : C_WHITE, true);
    } else if (!online_ssid()[0]) {
        set_card(SET_ONLINE, "ONLINE", "SET UP WI-FI", C_CYAN, C_GREY, true);
    } else {
        set_card(SET_ONLINE, "ONLINE", online_have_cache() ? "SYNCED" : "NOT SYNCED", C_CYAN,
                 online_have_cache() ? C_GREEN : C_GREY, true);
    }
    set_card(SET_QR, "LEADERBOARD QR", "", C_CYAN, C_WHITE, true);
    snprintf(buf, sizeof(buf), "V%s", esp_app_get_description()->version);
    set_card(SET_ABOUT, "ABOUT", buf, C_GREY, C_GREY, true);
    button(R_BACK_LOW, "BACK", false, C_GREY);
}

static void render_photo(void)
{
    char buf[40];
    g_events[A.ev]->render();
    /* an old photo: warm tint, letterbox, a flash at the start */
    gfx_fill_rect_alpha(0, 0, LCD_W, LCD_H, RGB(255, 210, 140), 70);
    gfx_fill_rect(0, 0, LCD_W, 58, C_BLACK);
    gfx_fill_rect(0, LCD_H - 70, LCD_W, 70, C_BLACK);
    gfx_text_c(240, 14, "PHOTO FINISH", 4, C_WHITE);
    if (A.photo_gap < 0.005f) {
        snprintf(buf, sizeof(buf), "DEAD HEAT!");
    } else {
        snprintf(buf, sizeof(buf), "%s BY %.3f S", A.photo_won ? "WON" : "LOST", A.photo_gap);
    }
    gfx_text_c(240, LCD_H - 52, buf, 3, A.photo_won ? C_GOLD : C_ORANGE);
    if (A.t < 0.18f) {
        gfx_fill_rect_alpha(0, 0, LCD_W, LCD_H, C_WHITE, (uint8_t)(255 * (1.0f - A.t / 0.18f)));
    }
}

static void render_tsetup(void)
{
    char buf[32];
    background();
    gfx_text_c(240, 12, "KNOCKOUT", 4, C_ORANGE);
    gfx_text_c(240, 46, T.n < 2 ? "TAP 2 TO 8 ATHLETES (SEED ORDER)" : "TAP TO ADD OR REMOVE", 2, C_CYAN);
    for (int i = 0; i < PLAYER_MAX; i++) {
        int pos = -1;
        for (int k = 0; k < T.n; k++) {
            if (T.seed[k] == i) {
                pos = k;
            }
        }
        draw_card(i, pos >= 0, false);
        if (pos >= 0) {
            const rect_t r = athlete_card(i);
            snprintf(buf, sizeof(buf), "%d", pos + 1);
            gfx_fill_circle(r.x + r.w - 26, r.y + 52, 16, C_ORANGE);
            gfx_text_c(r.x + r.w - 26, r.y + 45, buf, 2, C_BLACK);
        }
    }
    button((rect_t){24, 404, 120, 52}, "BACK", false, C_GREY);
    button((rect_t){150, 404, 180, 52}, T.ev_mode < 0 ? "RANDOM EVENTS" : s_ev_names[T.ev_mode], false, C_CYAN);
    snprintf(buf, sizeof(buf), "START %d", T.n);
    button((rect_t){336, 404, 120, 52}, T.n >= 2 ? buf : "START", T.n >= 2, C_GREEN);
}

/* one name in the bracket: flag + name, a bye, or still to come */
static void t_name(int x, int y, int slot, bool won)
{
    if (slot == -2) {
        gfx_text(x, y, "?", 2, C_GREY);
        return;
    }
    if (slot == -1) {
        gfx_text(x, y, "BYE", 2, RGB(80, 88, 110));
        return;
    }
    const player_t *pl = player_get(slot);
    flag_draw(pl->country, x, y + 1, 18, 12, 0.0f, 0.0f);
    gfx_text(x + 22, y, pl->name, 2, won ? C_GOLD : C_WHITE);
}

static void render_bracket(void)
{
    char buf[48];
    background();
    gfx_text(16, 12, "KNOCKOUT", 3, C_ORANGE);
    gfx_text(LCD_W - 16 - gfx_text_width(T.ev_mode < 0 ? "RANDOM EVENTS" : s_ev_names[T.ev_mode], 2), 18,
             T.ev_mode < 0 ? "RANDOM EVENTS" : s_ev_names[T.ev_mode], 2, C_CYAN);
    int levels = 0;
    for (int n = T.size; n > 1; n >>= 1) {
        levels++;
    }
    const int top = 50, H = 290, colw = 460 / levels;
    const int next = t_next();
    for (int d = levels - 1; d >= 0; d--) {
        const int col = levels - 1 - d;
        const int per = 1 << d;
        for (int j = 0; j < per; j++) {
            const int i = per - 1 + j;
            const int span = H / per, cy = top + j * span + span / 2;
            const int x = 10 + col * colw, w = colw - 10;
            const bool live = i == next;
            gfx_fill_rect(x, cy - 26, w, 52, live ? RGB(60, 40, 20) : C_DARK);
            gfx_fill_rect(x, cy - 26, 4, 52, live ? C_ORANGE : i == 0 ? C_GOLD : C_CYAN);
            const int a = T.node[2 * i + 1], b = T.node[2 * i + 2];
            t_name(x + 10, cy - 21, a, T.node[i] >= 0 && T.node[i] == a);
            t_name(x + 10, cy + 5, b, T.node[i] >= 0 && T.node[i] == b);
            if (d > 0) {
                gfx_fill_rect(x + w, cy - 1, 10, 2, C_GREY);   /* towards the next round */
            }
        }
    }
    /* what's next */
    if (next >= 0) {
        const player_t *pa = player_get(T.node[2 * next + 1]), *pb = player_get(T.node[2 * next + 2]);
        snprintf(buf, sizeof(buf), "%s VS %s", pa->name, pb->name);
        gfx_text_c(240, 352, next == 0 ? "THE FINAL" : levels > 1 && next <= 2 && T.size > 2 ? "SEMI-FINAL" : "NEXT MATCH", 2,
                   next == 0 ? C_GOLD : C_ORANGE);
        gfx_text_c(240, 374, buf, 2, C_WHITE);
    }
    button((rect_t){24, 404, 140, 52}, "QUIT", false, C_GREY);
    button((rect_t){316, 404, 140, 52}, "PLAY", next >= 0, C_GREEN);
}

static void render_champion(void)
{
    background();
    const int slot = T.node[0];
    const player_t *pl = slot >= 0 ? player_get(slot) : NULL;
    gfx_text_c(240, 16, "KNOCKOUT CHAMPION", 3, C_GOLD);
    if (pl) {
        flag_draw(pl->country, 90, 64, 300, 180, 6.0f, A.t * 6.0f);
        gfx_text_c(240, 262, pl->name, 5, C_WHITE);
        cup(240, 340, RGB(255, 200, 40));
        uint16_t body, band;
        player_look(&body, &band);
        stick_pose_t p;
        stick_pose_celebrate(&p, A.t);
        stick_shadow(390, 392, 0.8f);
        stick_style_me(&A.rib);
        stick_draw(390, 392, 0.8f, &p, body, C_WHITE);
    }
    button((rect_t){140, 404, 200, 52}, "MENU", A.t > 1.5f, C_GREEN);
}

static uint16_t tier_col(int tier)
{
    return tier == 2 ? RGB(255, 200, 40) : tier == 1 ? RGB(205, 210, 222) : RGB(205, 127, 50);
}

/* a little cup: bowl, handles, stem, base */
static void cup(int x, int y, uint16_t c)
{
    gfx_fill_rect(x - 10, y - 14, 20, 7, c);
    gfx_fill_circle((float)x, y - 7.0f, 10.0f, c);
    gfx_ring_alpha(x - 11.0f, y - 9.0f, 4.0f, 2.0f, c, 255);
    gfx_ring_alpha(x + 11.0f, y - 9.0f, 4.0f, 2.0f, c, 255);
    gfx_fill_rect(x - 2, y + 2, 4, 6, c);
    gfx_fill_rect(x - 8, y + 8, 16, 4, c);
}

static void render_trophy(void)
{
    char buf[40];
    background();
    const int slot = player_active_index();
    const player_t *pl = player_active();
    gfx_text(20, 14, "TROPHIES", 3, C_GOLD);
    snprintf(buf, sizeof(buf), "%s %d/%d", pl ? pl->name : "", trophy_count(slot), TR_COUNT);
    gfx_text(460 - gfx_text_width(buf, 2), 20, buf, 2, C_WHITE);
    if (A.troom_page == 0) {
        gfx_text_c(240, 46, "GEAR - TAP TO WEAR", 2, C_CYAN);
        for (int g = 0; g < GEAR_COUNT; g++) {
            const int y = 64 + g * 48;
            const bool un = gear_unlocked(slot, (gear_id_t)g);
            gfx_fill_rect(24, y, 432, 44, C_DARK);
            gfx_fill_rect(24, y, 5, 44, un ? C_GOLD : C_GREY);
            gfx_text(42, y + 4, g_gear[g].name, 2, un ? C_WHITE : C_GREY);
            if (un) {
                const bool on = gear_on(slot, (gear_id_t)g);
                gfx_fill_rect(372, y + 9, 64, 26, on ? C_GREEN : RGB(50, 58, 80));
                gfx_text(on ? 384 : 400, y + 15, on ? "ON" : "OFF", 2, on ? C_BLACK : C_WHITE);
                gfx_text(42, y + 24, "UNLOCKED", 2, C_GREEN);
            } else {
                snprintf(buf, sizeof(buf), "EARN %s", g_trophies[g_gear[g].unlock].name);
                gfx_text(42, y + 24, buf, 2, C_GREY);
            }
        }
        {
            /* victory dance: tap to cycle through the unlocked ones */
            const int y = 64 + GEAR_COUNT * 48;
            gfx_fill_rect(24, y, 432, 44, C_DARK);
            gfx_fill_rect(24, y, 5, 44, C_CYAN);
            snprintf(buf, sizeof(buf), "DANCE: %s", g_dance_names[dance_of(slot)]);
            gfx_text(42, y + 4, buf, 2, C_WHITE);
            int n = 0;
            for (int d = 0; d < DANCE_COUNT; d++) {
                n += dance_unlocked(slot, d);
            }
            snprintf(buf, sizeof(buf), n > 1 ? "TAP TO CHANGE (%d/%d)" : "MORE: EARN TROPHIES (%d/%d)", n, DANCE_COUNT);
            gfx_text(42, y + 24, buf, 2, n > 1 ? C_CYAN : C_GREY);
            /* a little preview */
            stick_pose_t dp;
            stick_pose_dance(&dp, dance_of(slot), A.t);
            stick_draw(410, y + 42, 0.38f, &dp, C_YELLOW, C_WHITE);
        }
    } else {
        const int first = (A.troom_page - 1) * 6;
        snprintf(buf, sizeof(buf), "PAGE %d/%d", A.troom_page, (TR_COUNT + 5) / 6);
        gfx_text_c(240, 46, buf, 2, C_GREY);
        for (int i = 0; i < 6 && first + i < TR_COUNT; i++) {
            const trophy_id_t t = (trophy_id_t)(first + i);
            const bool got = trophy_has(slot, t);
            const int y = 64 + i * 56;
            gfx_fill_rect(24, y, 432, 50, got ? RGB(30, 40, 70) : C_DARK);
            cup(54, y + 30, got ? tier_col(g_trophies[t].tier) : RGB(60, 66, 90));
            gfx_text(84, y + 7, g_trophies[t].name, 2, got ? C_WHITE : C_GREY);
            gfx_text(84, y + 27, g_trophies[t].how, 2, got ? tier_col(g_trophies[t].tier) : RGB(90, 98, 120));
        }
    }
    button((rect_t){24, 404, 100, 52}, "<", false, C_CYAN);
    button((rect_t){140, 404, 200, 52}, "BACK", false, C_GREY);
    button((rect_t){356, 404, 100, 52}, ">", false, C_CYAN);
}

/* "TROPHY!" over whatever screen comes after the event */
static void render_trophy_popup(void)
{
    trophy_id_t t;
    int slot;
    if (A.sc == SC_PLAY || A.sc == SC_REPLAY || !trophy_popup_peek(&t, &slot)) {
        return;
    }
    char buf[40];
    const float k = fminf(1.0f, A.pop_t / 0.25f);   /* slide in */
    const int y = 120 - (int)((1.0f - k) * 140.0f);
    gfx_fill_rect_alpha(30, y, 420, 170, C_BLACK, 200);
    gfx_fill_rect(30, y, 420, 4, tier_col(g_trophies[t].tier));
    gfx_fill_rect(30, y + 166, 420, 4, tier_col(g_trophies[t].tier));
    cup(240, y + 44, tier_col(g_trophies[t].tier));
    gfx_text_c(240, y + 66, "TROPHY UNLOCKED!", 2, C_GOLD);
    gfx_text_c(240, y + 90, g_trophies[t].name, 3, C_WHITE);
    gfx_text_c(240, y + 120, g_trophies[t].how, 2, C_GREY);
    for (int g = 0; g < GEAR_COUNT; g++) {
        if (g_gear[g].unlock == t) {
            snprintf(buf, sizeof(buf), "NEW GEAR: %s", g_gear[g].name);
            gfx_text_c(240, y + 144, buf, 2, C_CYAN);
        }
    }
    const player_t *pl = player_get(slot);
    if (A.nlu > 1 && pl) {
        gfx_text_c(240, y + 10, pl->name, 2, C_WHITE);
    }
}

static void render_daily(void)
{
    char buf[48], perf[24];
    background();
    gfx_text_c(240, 14, "DAILY CHALLENGE", 3, C_GOLD);
    online_daily_t dc;
    if (!online_daily(&dc)) {
        gfx_text_c(240, 150, "SYNC ONLINE TO GET", 3, C_WHITE);
        gfx_text_c(240, 186, "TODAY'S CHALLENGE", 3, C_WHITE);
        gfx_text_c(240, 240, "ONE EVENT A DAY FOR EVERYONE,", 2, C_GREY);
        gfx_text_c(240, 264, "3 TRIES, A WORLD LEADERBOARD", 2, C_GREY);
        button((rect_t){40, 404, 190, 52}, "BACK", false, C_GREY);
        button((rect_t){250, 404, 190, 52}, "ONLINE", true, C_CYAN);
        return;
    }
    const event_def_t *ev = g_events[dc.ev];
    gfx_text_c(240, 52, ev->name, 4, C_WHITE);
    static const char *const twist_line[3] = {"NORMAL RULES", "TURBO: EVERYTHING 20% FASTER", "MIRROR: LEFT AND RIGHT SWAPPED"};
    gfx_text_c(240, 94, twist_line[dc.twist], 2, dc.twist == TWIST_TURBO ? C_ORANGE : dc.twist == TWIST_MIRROR ? C_CYAN : C_GREY);

    /* you: tries, best today, streak */
    const int slot = player_active_index();
    const player_t *me_p = player_active();
    gfx_fill_rect(24, 120, 432, 74, C_DARK);
    if (me_p) {
        flag_draw(me_p->country, 36, 130, 42, 28, 1.5f, A.t * 5.0f);
        gfx_text(90, 132, me_p->name, 3, C_WHITE);
        const int left = daily_tries_left(slot);
        snprintf(buf, sizeof(buf), "TRIES LEFT %d/%d", left, DAILY_TRIES);
        gfx_text(444 - gfx_text_width(buf, 2), 132, buf, 2, left ? C_GREEN : C_RED);
        const float best = daily_best(slot);
        if (best >= 0.0f) {
            event_format(ev, best, perf, sizeof(perf));
            snprintf(buf, sizeof(buf), "BEST TODAY %s", perf);
        } else {
            snprintf(buf, sizeof(buf), "NO RESULT YET");
        }
        gfx_text(36, 168, buf, 2, C_GOLD);
    }
    const int streak = daily_streak();
    if (streak > 0) {
        snprintf(buf, sizeof(buf), "STREAK %d DAY%s", streak, streak == 1 ? "" : "S");
        gfx_text(444 - gfx_text_width(buf, 2), 168, buf, 2, C_ORANGE);
    }

    /* today's leaders at the last sync */
    gfx_text_c(240, 208, "TODAY'S TOP (LAST SYNC)", 2, C_CYAN);
    if (dc.n == 0) {
        gfx_text_c(240, 250, "NOBODY YET - BE THE FIRST!", 2, C_GREY);
    }
    for (int i = 0; i < dc.n; i++) {
        const int y = 236 + i * 30;
        event_format(ev, dc.top[i].perf, perf, sizeof(perf));
        snprintf(buf, sizeof(buf), "%d. %-8s %s", i + 1, dc.top[i].tag, perf);
        for (int c = 0; c < g_country_count; c++) {
            if (!strcmp(g_countries[c].code, dc.top[i].cc)) {
                flag_draw(c, 60, y, 24, 16, 0.0f, 0.0f);
            }
        }
        gfx_text(94, y, buf, 2, i == 0 ? C_GOLD : C_WHITE);
    }
    gfx_text_c(240, 384, "BEST TRY GOES UP AT THE NEXT SYNC", 2, C_GREY);
    button((rect_t){40, 404, 190, 52}, "BACK", false, C_GREY);
    const bool can = me_p && daily_tries_left(slot) > 0;
    button((rect_t){250, 404, 190, 52}, can ? "PLAY" : "DONE TODAY", can, C_GREEN);
}

static void render_about(void)
{
    char buf[48];
    background();
    gfx_text_c(240, 16, "ABOUT", 4, C_CYAN);
    gfx_text_c(240, 72, "STICKMAN DECATHLON", 3, C_YELLOW);
    snprintf(buf, sizeof(buf), "FIRMWARE %s", esp_app_get_description()->version);
    gfx_text_c(240, 112, buf, 2, C_WHITE);
    snprintf(buf, sizeof(buf), "ESP-MOSAICO BOARD V1.%d", board_revision() == 10 ? 0 : 2);
    gfx_text_c(240, 136, buf, 2, C_GREY);

    gfx_text_c(240, 182, "ANTHEM MELODIES", 2, C_GOLD);
    gfx_text_c(240, 206, "NATIONAL ANTHEMS OF THE WORLD", 2, C_WHITE);
    gfx_text_c(240, 230, "BY MAICARONS", 2, C_WHITE);
    gfx_text_c(240, 254, "LICENSE CC BY 4.0", 2, C_GREY);

    gfx_text_c(240, 300, "AN ORIGINAL FAN-MADE GAME", 2, C_WHITE);
    gfx_text_c(240, 324, "NOT AFFILIATED WITH ESPRESSIF", 2, C_GREY);
    gfx_text_c(240, 360, "RECORDS + FLASHER ONLINE:", 2, C_CYAN);
    gfx_text_c(240, 382, "SETTINGS > LEADERBOARD QR", 2, C_CYAN);
    button(R_BACK_LOW, "BACK", false, C_GREY);
}

static void render_qr(void)
{
    background();
    gfx_text_c(240, 12, "LEADERBOARD", 3, C_YELLOW);
    /* white square with a 3-module quiet zone, 8 px per module */
    const int px = 8, quiet = 3;
    const int size = (QR_BOARD_N + 2 * quiet) * px;
    const int x0 = (LCD_W - size) / 2, y0 = 46;
    gfx_fill_rect(x0, y0, size, size, C_WHITE);
    for (int r = 0; r < QR_BOARD_N; r++) {
        const int y = y0 + (quiet + r) * px;
        if (y + px <= gfx_clip_y0() || y >= gfx_clip_y1()) {
            continue;
        }
        for (int c = 0; c < QR_BOARD_N; c++) {
            if (QR_BOARD[r][c] == '#') {
                gfx_fill_rect(x0 + (quiet + c) * px, y, px, px, C_BLACK);
            }
        }
    }
    gfx_text_c(240, y0 + size + 10, "SCAN WITH YOUR PHONE", 2, C_WHITE);
    gfx_text_c(240, y0 + size + 32, "WORLD RECORDS + ATHLETES", 2, C_GREY);
    button(R_BACK_LOW, "BACK", false, C_GREY);
}

/* ---------- online screens ---------- */

static void render_online(void)
{
    char buf[64];
    background();
    gfx_text_c(240, 16, "ONLINE", 4, C_CYAN);
    gfx_text_c(240, 56, "WI-FI IS ONLY ON WHILE YOU SYNC", 2, C_GREY);
    snprintf(buf, sizeof(buf), "WI-FI  %s", online_ssid()[0] ? online_ssid() : "NOT SET UP");
    gfx_text(40, 84, buf, 2, online_ssid()[0] ? C_WHITE : C_ORANGE);
    snprintf(buf, sizeof(buf), "SERVER %s", online_server_configured() ? "READY" : "NOT SET UP YET");
    gfx_text(40, 112, buf, 2, online_server_configured() ? C_WHITE : C_ORANGE);
    snprintf(buf, sizeof(buf), "RECORDS %s", online_have_cache() ? "CACHED" : online_last_sync() ? "-" : "NEVER SYNCED");
    gfx_text(40, 140, buf, 2, online_have_cache() ? C_GREEN : C_GREY);
    const bool busy = online_state() == ON_BUSY;
    button((rect_t){40, 196, 190, 52}, "SET UP WI-FI", false, C_CYAN);
    button((rect_t){250, 196, 190, 52}, busy ? "CANCEL" : "SYNC NOW", !busy, busy ? C_RED : C_GREEN);
    if (online_state() != ON_IDLE) {
        const uint16_t c = online_state() == ON_OK ? C_GREEN : online_state() == ON_FAIL ? C_ORANGE : C_WHITE;
        gfx_text_c(240, 274, online_msg(), 2, c);
        if (online_detail()[0] && !busy) {
            /* the exact cause, readable: split over two lines if it's long */
            const char *d = online_detail();
            const int len = (int)strlen(d);
            if (len <= 38) {
                gfx_text_c(240, 298, d, 2, C_ORANGE);
            } else {
                int cut = len / 2;
                while (cut > 0 && d[cut] != ' ') {
                    cut--;
                }
                if (cut == 0) {
                    cut = 38;
                }
                char a[48];
                snprintf(a, sizeof(a), "%.*s", cut, d);
                gfx_text_c(240, 296, a, 2, C_ORANGE);
                gfx_text_c(240, 316, d + cut + (d[cut] == ' '), 2, C_ORANGE);
            }
        }
        if (busy) {
            gfx_fill_rect(90, 304, 300, 10, C_DARK);
            gfx_fill_rect(90, 304, (int)(300 * online_progress()), 10, C_CYAN);
        }
    }
    if (online_update_available() && !busy) {
        /* newer firmware on the website: one tap installs it (records and athletes stay) */
        snprintf(buf, sizeof(buf), "UPDATE TO %s", online_update_version());
        button((rect_t){100, 334, 280, 48}, buf, ((int)(A.t * 2.0f) & 1) == 0, C_GOLD);
        gfx_text_c(240, 386, "KEEPS RECORDS + ATHLETES", 2, C_GREY);
    } else {
        gfx_text_c(240, 346, "SWAPS RECORDS + GHOSTS", 2, C_GREY);
        gfx_text_c(240, 370, "LEADERBOARD: SETTINGS > QR", 2, C_CYAN);
    }
    button((rect_t){170, 404, 140, 48}, "BACK", false, C_GREY);
}

static void render_wifi_list(void)
{
    background();
    gfx_text_c(240, 16, "PICK YOUR WI-FI", 3, C_CYAN);
    if (online_state() == ON_BUSY) {
        gfx_text_c(240, 200, "SCANNING...", 3, C_WHITE);
    } else if (online_scan_count() == 0) {
        gfx_text_c(240, 200, online_msg(), 2, C_ORANGE);
    }
    for (int i = 0; i < online_scan_count() && i < 7; i++) {
        const wifi_ap_t *ap = online_scan_ap(i);
        const int y = 64 + i * 46;
        gfx_fill_rect(30, y, 420, 42, C_DARK);
        gfx_text(44, y + 12, ap->ssid, 2, C_WHITE);
        /* signal bars */
        const int bars = ap->rssi > -55 ? 4 : ap->rssi > -67 ? 3 : ap->rssi > -78 ? 2 : 1;
        for (int b = 0; b < 4; b++) {
            gfx_fill_rect(404 + b * 9, y + 30 - b * 6, 6, 6 + b * 6, b < bars ? C_GREEN : C_GREY);
        }
        if (!ap->open) {
            gfx_text(380, y + 14, "*", 2, C_GOLD);   /* needs a password */
        }
    }
    button((rect_t){40, 404, 190, 48}, "SCAN AGAIN", false, C_CYAN);
    button((rect_t){250, 404, 190, 48}, "BACK", false, C_GREY);
}

static void render_wifi_pass(void)
{
    char buf[80];
    background();
    gfx_text_c(240, 14, "WI-FI PASSWORD", 3, C_CYAN);
    gfx_text_c(240, 46, A.wifi_ssid, 2, C_WHITE);
    gfx_fill_rect(20, 74, 440, 56, C_DARK);
    const int len = (int)strlen(A.wifi_pass);
    if (A.show_pass) {
        /* the last 34 characters fit */
        snprintf(buf, sizeof(buf), "%s", A.wifi_pass + (len > 34 ? len - 34 : 0));
    } else {
        int k = 0;
        for (; k < len && k < 34; k++) {
            buf[k] = '*';
        }
        buf[k] = 0;
    }
    gfx_text(30, 94, buf, 2, C_WHITE);
    if (((int)(A.t * 3.0f) & 1) == 0) {
        gfx_fill_rect(30 + (int)strlen(buf) * 12, 92, 3, 18, C_YELLOW);
    }
    const char *keys = s_kb[A.kb_page];
    const int nkeys = (int)strlen(keys);
    for (int i = 0; i < nkeys && i < 40; i++) {
        const rect_t r = kb_key(i);
        const bool down = A.touching && A.in.tx >= r.x && A.in.tx < r.x + r.w && A.in.ty >= r.y && A.in.ty < r.y + r.h;
        gfx_fill_rect(r.x, r.y, r.w, r.h, down ? C_CYAN : C_DARK);
        char ch[2] = {keys[i], 0};
        gfx_text_c(r.x + r.w / 2, r.y + 13, ch, 3, down ? C_BLACK : C_WHITE);
    }
    static const char *const page[3] = {"ABC", "#+=", "abc"};
    button(kb_fn(0), page[A.kb_page], false, C_ORANGE);
    button(kb_fn(1), "SPACE", false, C_ORANGE);
    button(kb_fn(2), "DEL", false, C_ORANGE);
    button(kb_fn(3), A.show_pass ? "-" : "?", A.show_pass, C_ORANGE);
    button(kb_fn(4), "SAVE", true, C_GREEN);
    button((rect_t){400, 10, 70, 40}, "<", false, C_GREY);
}

/* ---------- athlete screens ---------- */

/* one athlete card (shared by ATHLETES and the LINEUP) */
static void draw_card(int i, bool hilite, bool tools)
{
    const rect_t r = athlete_card(i);
    const player_t *p = player_get(i);
    gfx_fill_rect(r.x, r.y, r.w, r.h, hilite ? RGB(30, 50, 96) : C_DARK);
    if (!p->name[0]) {
        gfx_fill_rect(r.x, r.y, 4, r.h, C_GREY);
        gfx_text_c(r.x + r.w / 2, r.y + 30, tools ? "+ NEW ATHLETE" : "EMPTY", 2, tools ? C_CYAN : C_GREY);
        return;
    }
    const uint16_t jc = p->country < g_country_count ? g_countries[p->country].main : C_GREY;
    gfx_fill_rect(r.x, r.y, 5, r.h, jc);
    flag_draw(p->country, r.x + 12, r.y + 10, 52, 35, hilite ? 2.5f : 0.0f, A.t * 6.0f + i);
    gfx_text(r.x + 72, r.y + 8, p->name, 2, C_WHITE);
    gfx_text(r.x + 72, r.y + 28, p->country < g_country_count ? g_countries[p->country].name : "NO NATION", 1,
             hilite ? C_GOLD : C_GREY);
    if (tools) {
        button(card_edit(r), "EDIT", false, C_CYAN);
        button(card_del(r), A.confirm_del == i ? "OK" : "X", A.confirm_del == i, C_RED);
    }
}

static void render_players(void)
{
    background();
    gfx_text_c(240, 14, "ATHLETES", 4, C_YELLOW);
    for (int i = 0; i < PLAYER_MAX; i++) {
        draw_card(i, i == player_active_index(), true);
    }
    gfx_text_c(240, 386, "TAP AN ATHLETE TO PLAY AS THEM", 2, C_CYAN);
    button((rect_t){170, 404, 140, 48}, "BACK", false, C_GREY);
}

static void render_lineup(void)
{
    char buf[24];
    background();
    gfx_text_c(240, 10, "WHO'S PLAYING?", 3, C_YELLOW);
    gfx_text_c(240, 40, "TAP UP TO 4 ATHLETES - TAKE TURNS", 2, C_CYAN);
    for (int i = 0; i < PLAYER_MAX; i++) {
        const int pos = lineup_pos(i);
        draw_card(i, pos >= 0, false);
        if (pos >= 0) {
            const rect_t r = athlete_card(i);
            gfx_fill_rect(r.x, r.y, r.w, 3, C_GOLD);
            gfx_fill_rect(r.x, r.y + r.h - 3, r.w, 3, C_GOLD);
            gfx_fill_rect(r.x + r.w - 3, r.y, 3, r.h, C_GOLD);
            snprintf(buf, sizeof(buf), "P%d", pos + 1);
            gfx_fill_circle(r.x + r.w - 26, r.y + 52, 16, C_GOLD);
            gfx_text_c(r.x + r.w - 26, r.y + 45, buf, 2, C_BLACK);
        }
    }
    gfx_text_c(240, 386, "ADD ATHLETES: TAP YOUR NAME", 2, C_GREY);
    button((rect_t){40, 404, 190, 52}, "BACK", false, C_GREY);
    snprintf(buf, sizeof(buf), A.nlu > 1 ? "START %dP" : "START", A.nlu);
    button((rect_t){250, 404, 190, 52}, buf, A.nlu > 0, C_GREEN);
}

static void render_name(void)
{
    background();
    gfx_text_c(240, 10, "ATHLETE NAME", 3, C_YELLOW);
    /* eight letter slots */
    const int cw = 44, x0 = 240 - 4 * cw;
    const int len = (int)strlen(A.edit_name);
    for (int i = 0; i < PLAYER_NAME_LEN; i++) {
        const int x = x0 + i * cw;
        gfx_fill_rect(x + 4, 96, cw - 8, 4, i == len && ((int)(A.t * 3.0f) & 1) ? C_YELLOW : C_GREY);
        if (i < len) {
            char ch[2] = {A.edit_name[i], 0};
            gfx_text_c(x + cw / 2, 56, ch, 5, C_WHITE);
        }
    }
    for (int i = 0; i < NKEYS + 2; i++) {
        const rect_t r = key_rect(i);
        const bool down = A.touching && A.in.tx >= r.x && A.in.tx < r.x + r.w && A.in.ty >= r.y && A.in.ty < r.y + r.h;
        gfx_fill_rect(r.x, r.y, r.w, r.h, down ? C_CYAN : C_DARK);
        gfx_fill_rect(r.x, r.y + r.h - 3, r.w, 3, i >= NKEYS ? C_ORANGE : RGB(40, 70, 130));
        if (i < NKEYS) {
            char ch[2] = {s_keys[i], 0};
            gfx_text_c(r.x + r.w / 2, r.y + 10, ch, 3, down ? C_BLACK : C_WHITE);
        } else {
            gfx_text_c(r.x + r.w / 2, r.y + 13, i == NKEYS ? "SPACE" : "DEL", 2, down ? C_BLACK : C_WHITE);
        }
    }
    button((rect_t){40, 404, 190, 52}, "BACK", false, C_GREY);
    button((rect_t){250, 404, 190, 52}, "NATION >", len > 0, C_GREEN);
}

static void render_country(void)
{
    char buf[24];
    background();
    gfx_text_c(240, 12, "PICK YOUR NATION", 3, C_YELLOW);
    /* carousel: the chosen flag big and waving, neighbours small at the sides */
    const int base = (int)floorf(A.car_pos);
    for (int k = -2; k <= 3; k++) {
        const int idx = ((base + k) % g_country_count + g_country_count) % g_country_count;
        const float off = (base + k) - A.car_pos;
        const float a = fabsf(off);
        if (a > 2.2f) {
            continue;
        }
        const float s = a < 1.0f ? 1.0f - 0.55f * a : 0.45f - 0.1f * (a - 1.0f);
        const float w = 240.0f * s, h = 160.0f * s;
        const float cx = 240.0f + off * 190.0f;
        flag_draw(idx, cx - w / 2, 160.0f - h / 2, w, h, a < 0.5f ? 6.0f : 0.0f, A.t * 6.0f);
        if (a > 0.5f) {
            gfx_fill_rect_alpha((int)(cx - w / 2), (int)(160.0f - h / 2), (int)w, (int)h, C_BG, 110);
        }
    }
    const country_t *c = &g_countries[A.edit_country];
    gfx_text_c(240, 256, c->name, 4, C_WHITE);
    snprintf(buf, sizeof(buf), "%s  %d/%d", c->ioc, A.edit_country + 1, g_country_count);
    gfx_text_c(240, 296, buf, 2, C_CYAN);
    gfx_text_c(24, 150, "<", 4, C_WHITE);
    gfx_text_c(456, 150, ">", 4, C_WHITE);
    const bool playing = A.car_rest > 0.6f && audio_tune_playing();
    gfx_text_c(240, 328, playing ? "~ NATIONAL ANTHEM ~" : "TILT OR TAP TO SPIN", 2, playing ? C_GOLD : C_GREY);
    gfx_text_c(240, 354, A.edit_name, 2, C_WHITE);
    button((rect_t){40, 404, 190, 52}, "< NAME", false, C_GREY);
    button((rect_t){250, 404, 190, 52}, "SIGN UP!", true, C_GREEN);
}

static void render_card(void)
{
    const player_t *p = player_active();
    gfx_fill_rect(0, 0, LCD_W, LCD_H, C_BG);
    if (!p) {
        return;
    }
    const country_t *c = &g_countries[p->country < g_country_count ? p->country : 0];
    /* the card flies in from below and settles */
    const float k = fminf(1.0f, A.t / 0.6f);
    const float e = 1.0f - (1.0f - k) * (1.0f - k) * (1.0f - k);
    const int cy = (int)(480.0f - 452.0f * e);
    gfx_fill_rect(40, cy, 400, 372, C_GOLD);
    gfx_fill_rect(46, cy + 6, 388, 360, C_PANEL);
    gfx_fill_rect(46, cy + 6, 388, 30, c->main);
    gfx_text_c(240, cy + 13, "OFFICIAL ATHLETE", 2, c->main == C_WHITE ? C_BLACK : C_WHITE);
    flag_draw(p->country, 70, cy + 52, 210, 140, 6.0f, A.t * 6.0f);
    /* the athlete, in national colours */
    stick_pose_t sp;
    stick_pose_victory(&sp, A.t);
    stick_shadow(360, cy + 194, 0.9f);
    stick_draw(360, cy + 194, 0.9f, &sp, c->main, C_WHITE);
    gfx_text_c(240, cy + 212, p->name, 6, C_WHITE);
    gfx_fill_rect(80, cy + 266, 320, 3, c->second);
    gfx_text_c(240, cy + 280, c->name, 3, C_YELLOW);
    gfx_text_c(240, cy + 314, c->ioc, 2, C_CYAN);
    for (int i = 0; i < 40; i++) {
        const float w = 3.0f + 3.0f * fabsf(sinf(A.conf[i].rot));
        gfx_fill_rect((int)(A.conf[i].x - w / 2), (int)A.conf[i].y, (int)w, 7, A.conf[i].c);
    }
    if (A.t > 1.2f) {
        button((rect_t){140, 410, 200, 52}, "LETS GO!", true, C_GREEN);
    }
}

static void render(void)
{
    switch (A.sc) {
    case SC_MENU:     render_menu(); break;
    case SC_EVENTS:   render_events(); break;
    case SC_INTRO:    render_intro(); break;
    case SC_PLAY:
        g_events[A.ev]->render();
        if (A.paused) {
            gfx_fill_rect_alpha(0, 0, LCD_W, LCD_H, C_BLACK, 170);
            gfx_text_c(240, 84, "PAUSED", 5, C_WHITE);
            int it[5];
            const int n = pause_items(it);
            for (int i = 0; i < n; i++) {
                switch (it[i]) {
                case PI_GO:    button(pause_rect(i), "RESUME", true, C_GREEN); break;
                case PI_RECAL: button(pause_rect(i), "RECALIBRATE", false, C_WHITE); break;
                case PI_AGAIN: button(pause_rect(i), "RESTART", false, C_YELLOW); break;
                case PI_QUIT:  button(pause_rect(i), "QUIT", false, C_GREY); break;
                default:
                    button(pause_rect(i), A.daily ? "GIVE UP (USES A TRY)" : "SKIP EVENT (0 PTS)", false, C_RED);
                    break;
                }
            }
            if (g_events[A.ev]->recal) {
                gfx_text_c(240, 150 + n * 66 + 8, "RECALIBRATE: HOLD THE BOARD LEVEL", 2, C_GREY);
            }
        }
        break;
    case SC_REPLAY:   render_replay(); break;
    case SC_RESULT:   render_result(); break;
    case SC_SUMMARY:  render_summary(); break;
    case SC_RECORDS:  render_records(); break;
    case SC_SETTINGS: render_settings(); break;
    case SC_ONLINE:   render_online(); break;
    case SC_WIFI_LIST: render_wifi_list(); break;
    case SC_WIFI_PASS: render_wifi_pass(); break;
    case SC_PLAYERS:  render_players(); break;
    case SC_NAME:     render_name(); break;
    case SC_COUNTRY:  render_country(); break;
    case SC_CARD:     render_card(); break;
    case SC_LINEUP:   render_lineup(); break;
    case SC_STANDINGS: render_standings(); break;
    case SC_ABOUT:    render_about(); break;
    case SC_QR:       render_qr(); break;
    case SC_DAILY:    render_daily(); break;
    case SC_TROPHY:   render_trophy(); break;
    case SC_PHOTO:    render_photo(); break;
    case SC_TSETUP:   render_tsetup(); break;
    case SC_BRACKET:  render_bracket(); break;
    case SC_CHAMPION: render_champion(); break;
    }
    if (A.touching && A.sc != SC_PLAY && A.sc != SC_REPLAY) {
        gfx_ring_alpha((float)A.in.tx, (float)A.in.ty, 20.0f, 3.0f, C_WHITE, 200);
    }
    render_trophy_popup();
    if (A.sc == SC_MENU) {
        batt_icon(LCD_W - 50, 8, true);
    } else if (A.batt_ok && !A.batt.charging && A.batt.pct < 10 && ((int)(A.t * 2.0f) & 1) == 0) {
        batt_icon(LCD_W / 2 - 17, 4, false);   /* running low: blink on every screen */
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
    players_init();
    daily_init();
    trophies_init();
    trophies_from_records();
    online_init();
    ghost_init();
    bright_load();
    go(SC_MENU);
    if (!player_active()) {
        open_editor(0);   /* first boot: sign up an athlete */
    }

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
