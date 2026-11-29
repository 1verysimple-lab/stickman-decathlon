/*
 * Kayak Race — ESP-Mosaico (ESP32-S31)
 *
 * Modes:
 *   - SPRINT 200M  : Rhythm duel vs 3 CPU rival styles, 4 river zones, NVS Ghost Kayak
 *   - SLALOM 200M  : Real kayak steering (double-stroke / deep lean) through gates, logs & boost chutes
 *   - ENDLESS      : Survival river ahead of a roaring chase wave
 *   - 2P RACE      : Zero-config ESP-NOW head-to-head between two Mosaico boards
 *
 * Controls:
 *   Title : Tilt L/R (x2) or AI button (x2) = Start
 *           Short press BOOT = Cycle Mode
 *           Hold AI (1.2s)   = Toggle Buzz (saved in NVS)
 *           Hold BOOT (1.2s) = Toggle Sound (saved in NVS)
 *   Race  : Tilt L/R in rhythm to paddle (gyro adds snap bonus)
 *           Pitch forward OR tap AI when SURGE READY = 2.2s Hydro Surge
 *           (Without IMU, AI & BOOT act as paddles)
 *   Finish: Row (or AI) = Race Again | Short press BOOT = Back to Title
 */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_random.h"
#include "board.h"
#include "gfx.h"
#include "game.h"
#include "audio.h"
#include "storage.h"
#include "net.h"
#include "sprites.h"   /* generated from the PNGs in art/ at build time */
#include "event.h"


/* ---------- tuning ---------- */
#define RACE_LEN      200.0f   /* metres */
#define PPM           18.0f    /* pixels per metre */
#define PLAYER_SY     308.0f   /* base screen y of player's boat */
#define LANE_ME       142.0f   /* left lane */
#define LANE_CPU      338.0f   /* right lane */
#define BUOY_X        240.0f
#define BLADE_X       70.0f    /* paddle blade tip distance from boat centre */
#define PADDLE_DY     2.0f     /* paddle pivot below sprite centre */
#define RIVER_L       44
#define RIVER_R       436
#define START_D       4.0f
#define BOW           3.7f     /* half kayak sprite length, in metres */

#define K_STROKE      1.0f     /* speed added by a perfect stroke at top speed */
#define DRAG_Q        0.05f    /* quadratic water drag */
#define DRAG_L        0.10f    /* linear drag */
#define VTOP          4.5f     /* cruising speed curve reference */
#define VMAX          7.0f
#define VMAX_SURGE    8.4f
#define SURGE_NEED    6        /* PERFECT strokes to charge Hydro Surge */
#define SURGE_DUR     2.2f

#define TILT_TH_START 0.18f
#define TILT_TH_END   0.55f
#define TILT_STAGES   4        /* "TILT DEEPER!" warnings at 25/50/75 % */
#define TILT_AXIS     0        /* 0 = accel X, 1 = accel Y */
#define TILT_SIGN     1.0f

/* ---------- colours ---------- */
#define C_WATER      RGB(24, 98, 168)
#define C_WATER_DEEP RGB(16, 78, 146)
#define C_WATER_SHAL RGB(38, 122, 188)
#define C_RAPIDS     RGB(32, 128, 198)
#define C_RIPPLE     RGB(74, 154, 218)
#define C_FOAM       RGB(228, 244, 255)
#define C_CYAN       RGB(60, 235, 255)
#define C_GOLD       RGB(255, 215, 64)
#define C_GRASS      RGB(46, 125, 50)
#define C_SAND       RGB(214, 190, 120)
#define C_TREE       RGB(27, 94, 32)
#define C_TREE_L     RGB(67, 160, 71)
#define C_WHITE      RGB(255, 255, 255)
#define C_BLACK      RGB(0, 0, 0)
#define C_RED        RGB(229, 57, 53)
#define C_YELLOW     RGB(255, 202, 40)
#define C_ORANGE     RGB(255, 140, 0)
#define C_GREEN      RGB(102, 230, 120)
#define C_LBLUE      RGB(130, 200, 255)
#define C_PANEL      RGB(14, 30, 60)
#define C_DARK       RGB(10, 20, 40)
#define C_GREY       RGB(100, 112, 134)
#define C_CPU        RGB(40, 140, 255)
#define C_SPRINTER   RGB(50, 220, 110)
#define C_CLOSER     RGB(205, 90, 245)
#define C_WOOD       RGB(122, 74, 38)
#define C_WOOD_L     RGB(162, 106, 60)
#define C_BL_ON      RGB(40, 140, 255)
#define C_BL_OFF     RGB(25, 55, 95)
#define C_BR_ON      RGB(235, 45, 55)
#define C_BR_OFF     RGB(90, 30, 35)

typedef enum { ST_TITLE, ST_SETTINGS, ST_LOBBY, ST_COUNT, ST_RACE, ST_FINISH } state_t;

/* CPU difficulty ladder {tempo, power}, simulated over the 200 m sprint (zones
 * included). Tuned around Blues' PB of 33.67 s: level 10 is just faster. */
#define MAX_LEVEL 10
static const float s_ladder[MAX_LEVEL][2] = {
    {1.152f, 0.882f},   /* L1:  ~66.0 s */
    {1.114f, 0.939f},   /* L2:  ~60.0 s */
    {1.078f, 0.993f},   /* L3:  ~55.0 s */
    {1.042f, 1.048f},   /* L4:  ~50.4 s */
    {1.007f, 1.100f},   /* L5:  ~46.5 s */
    {0.968f, 1.158f},   /* L6:  ~43.0 s */
    {0.917f, 1.235f},   /* L7:  ~39.4 s */
    {0.875f, 1.298f},   /* L8:  ~37.2 s */
    {0.818f, 1.383f},   /* L9:  ~35.0 s */
    {0.719f, 1.531f},   /* L10: ~32.8 s */
};

/* Touch buttons on the settings screen (x, y, w, h). */
enum { B_SPRINT, B_SLALOM, B_ENDLESS, B_2P, B_LVL_DN, B_LVL_UP, B_BUZZ, B_SOUND, B_DONE, B_COUNT };
static const struct { int x, y, w, h; } s_btn[B_COUNT] = {
    [B_SPRINT]  = {56, 92, 178, 50},  [B_SLALOM] = {246, 92, 178, 50},
    [B_ENDLESS] = {56, 152, 178, 50}, [B_2P]     = {246, 152, 178, 50},
    [B_LVL_DN]  = {56, 236, 70, 50},  [B_LVL_UP] = {354, 236, 70, 50},
    [B_BUZZ]    = {56, 318, 178, 50}, [B_SOUND]  = {246, 318, 178, 50},
    [B_DONE]    = {150, 394, 180, 50},
};
/* Title-screen touch targets. */
#define T_MODE_X 64
#define T_MODE_Y 108
#define T_MODE_W 352
#define T_MODE_H 50
#define T_SET_X  150
#define T_SET_Y  330
#define T_SET_W  180
#define T_SET_H  48
/* Finish / lobby "MENU" button. */
#define T_MENU_X 170
#define T_MENU_Y 342
#define T_MENU_W 140
#define T_MENU_H 44
typedef enum { MODE_SPRINT, MODE_SLALOM, MODE_ENDLESS, MODE_2P, MODE_COUNT } mode_t;
typedef enum { RIVAL_METRONOME, RIVAL_SPRINTER, RIVAL_CLOSER } rival_t;
typedef enum { ZONE_CALM, ZONE_RAPIDS, ZONE_HEADWIND, ZONE_STADIUM } zone_t;

typedef struct {
    float x, vx;        /* lateral position (px) and velocity (px/s) */
    float d, v;         /* distance (m) and forward speed (m/s) */
    float paddle;       /* visual paddle lean (-1..1) */
    float yaw, yaw_v;   /* hull yaw angle (rad) & angular velocity */
    float last_t;       /* time of last stroke */
    int side;           /* side of last stroke: -1 left, 1 right, 0 none */
    float fin;          /* finish time, <0 while racing */
    float pull_left, pull_rate;
} boat_t;

typedef struct {
    float x, d, vx, vd, life, max_life;
    uint16_t col;
    bool screen_space;  /* true for finish confetti */
} part_t;

typedef struct {
    float x, d, r, max_r, life, max_life;
    uint16_t col;
} ring_t;

typedef enum { OBS_NONE, OBS_LOG, OBS_GATE, OBS_CHUTE } obs_kind_t;
typedef struct {
    obs_kind_t kind;
    float x, d, hw, len;   /* centre x (px), distance d (m), half-width (px), length (m) */
    bool hit;              /* triggered / passed */
} obs_t;

#define NPART 96
#define NRING 24
#define NOBS  48

static part_t s_part[NPART];
static ring_t s_ring[NRING];
static obs_t  s_obs[NOBS];

static const char *s_mode_names[MODE_COUNT] = {
    "SPRINT 200M", "SLALOM 200M", "ENDLESS RIVER", "2P VS RACE"
};

static const float s_combo_notes[10] = {
    523.25f, 587.33f, 659.25f, 783.99f, 880.00f,
    1046.5f, 1174.7f, 1318.5f, 1568.0f, 1760.0f
};

static struct {
    state_t st;
    mode_t mode;
    save_data_t save;

    float t;            /* time in current state */
    float race_t;
    boat_t me, cpu;
    float cam;          /* camera distance (m) */
    float shake_t;      /* camera impact shake timer */

    /* IMU state */
    float tilt, center;
    float pitch, pitch_center;
    float ax, ay, az, gx, gy, gz;
    float gyro_roll;    /* filtered roll rate (deg/s) */
    float cal_sum, cal_pitch_sum;
    int cal_n;
    bool imu_ok;

    /* Menus & button holds */
    int menu_side, menu_strokes;
    float hold_ai_t, hold_boot_t;
    bool hold_ai_done, hold_boot_done;

    /* Rhythm, combo, surge & stats */
    int combo, best_combo;
    int strokes_total, strokes_perfect;
    float max_speed;
    int surge_charge;   /* 0..SURGE_NEED */
    float surge_t;      /* active hydro-surge remaining (s) */
    bool first_stroke_done;
    bool false_start;
    float false_pen_t;
    bool new_record;

    /* HUD notifications */
    const char *msg;
    float msg_t;
    uint16_t msg_col;
    const char *zone_msg;
    float zone_msg_t;
    uint16_t zone_msg_col;
    zone_t last_zone;
    int th_stage;
    float deep_t;
    int cue;

    /* Level, rival, endless & slalom */
    int level, winner;
    rival_t rival;
    float cpu_next;
    int cpu_side;
    float wave_d, wave_v;
    int endless_cp;
    float next_obs_d;
    float rapids_haptic_t;

    /* Ghost recording */
    uint16_t rec_dm[GHOST_MAX_SAMPLES];
    int rec_len;
    float rec_next_t;

    /* 2P ESP-NOW */
    bool lobby_ready;
    float net_tx_t;
    net_peer_t peer;

    /* Touch (fed by the app) */
    bool touching, touch_was, tap;
    int tx, ty;
    bool done;          /* event finished: hand the result back to the app */

    int fps;
} G;

/* A tap (finger just went down) inside the rectangle. */
static bool tapped(int x, int y, int w, int h)
{
    return G.tap && G.tx >= x && G.tx < x + w && G.ty >= y && G.ty < y + h;
}

static void tap_feedback(void)
{
    board_vibrate(15);
    audio_tone(880.0f, 990.0f, 40, 0.35f);
}

static inline float frand(void)
{
    return (esp_random() & 0xFFFF) / 65535.0f;
}

static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline uint32_t hash(int k)
{
    uint32_t h = (uint32_t)k * 2654435761u;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    return h;
}

static inline float player_sy(void)
{
    /* Shift player gently down at top speed so you see further downriver. */
    float speed_shift = clampf(G.me.v / VMAX, 0.0f, 1.0f) * 26.0f;
    return PLAYER_SY + speed_shift;
}

static inline float sy_of(float d)
{
    return player_sy() - (d - G.cam) * PPM;
}

static inline float d_at(float sy)
{
    return G.cam + (player_sy() - sy) / PPM;
}

static zone_t zone_at(float d)
{
    if (d < 0.0f) d = 0.0f;
    if (G.mode == MODE_ENDLESS) {
        int seg = ((int)(d / 60.0f)) % 4;
        return (zone_t)seg;
    }
    if (d < 50.0f) return ZONE_CALM;
    if (d < 100.0f) return ZONE_RAPIDS;
    if (d < 150.0f) return ZONE_HEADWIND;
    return ZONE_STADIUM;
}

static rival_t rival_for_level(int lv)
{
    switch ((lv - 1) % 3) {
    case 0:  return RIVAL_METRONOME;
    case 1:  return RIVAL_SPRINTER;
    default: return RIVAL_CLOSER;
    }
}

static const char *rival_name(rival_t r)
{
    switch (r) {
    case RIVAL_METRONOME: return "METRONOME";
    case RIVAL_SPRINTER:  return "SPRINTER";
    default:              return "CLOSER";
    }
}

static uint16_t rival_color(rival_t r)
{
    if (G.mode == MODE_2P) return C_CPU;
    switch (r) {
    case RIVAL_METRONOME: return C_CPU;
    case RIVAL_SPRINTER:  return C_SPRINTER;
    default:              return C_CLOSER;
    }
}

static float tilt_th(void)
{
    if (G.st != ST_RACE && G.st != ST_FINISH) {
        return TILT_TH_START;
    }
    float p = (G.mode == MODE_ENDLESS)
              ? clampf(G.me.d / 350.0f, 0.0f, 1.0f)
              : clampf(G.me.d / RACE_LEN, 0.0f, 1.0f);
    return TILT_TH_START + (TILT_TH_END - TILT_TH_START) * p;
}

/* ---------- particles & water rings ---------- */

static void spawn_splash(float x, float d, float dir, uint16_t col, int count)
{
    int made = 0;
    for (int i = 0; i < NPART && made < count; i++) {
        if (s_part[i].life > 0.0f) continue;
        float life = 0.32f + frand() * 0.30f;
        s_part[i] = (part_t){
            .x = x, .d = d,
            .vx = dir * (30.0f + frand() * 65.0f) + (frand() - 0.5f) * 42.0f,
            .vd = (frand() - 0.7f) * 3.0f,
            .life = life, .max_life = life,
            .col = col, .screen_space = false,
        };
        made++;
    }
}

static void spawn_ring(float x, float d, float max_r, uint16_t col)
{
    for (int i = 0; i < NRING; i++) {
        if (s_ring[i].life > 0.0f) continue;
        s_ring[i] = (ring_t){
            .x = x, .d = d,
            .r = 4.0f, .max_r = max_r,
            .life = 0.65f, .max_life = 0.65f,
            .col = col,
        };
        return;
    }
}

static void spawn_confetti(void)
{
    static const uint16_t cols[] = {C_YELLOW, C_GREEN, C_CYAN, C_RED, C_ORANGE, C_WHITE, C_CLOSER};
    int made = 0;
    for (int i = 0; i < NPART && made < 48; i++) {
        if (s_part[i].life > 0.0f) continue;
        float life = 1.6f + frand() * 1.4f;
        s_part[i] = (part_t){
            .x = 60.0f + frand() * 360.0f,
            .d = -10.0f - frand() * 90.0f,   /* screen y in screen_space mode */
            .vx = (frand() - 0.5f) * 90.0f,
            .vd = 75.0f + frand() * 110.0f,  /* screen vy */
            .life = life, .max_life = life,
            .col = cols[esp_random() % (sizeof(cols) / sizeof(cols[0]))],
            .screen_space = true,
        };
        made++;
    }
}

/* ---------- slalom / endless course generator ---------- */

static void add_obs(obs_kind_t kind, float x, float d, float hw, float len)
{
    for (int i = 0; i < NOBS; i++) {
        if (s_obs[i].kind == OBS_NONE) {
            s_obs[i] = (obs_t){.kind = kind, .x = x, .d = d, .hw = hw, .len = len, .hit = false};
            return;
        }
    }
}

static void generate_segment_obs(float from_d, float to_d, uint32_t seed)
{
    float d = from_d;
    int idx = (int)(from_d * 0.5f);
    while (d < to_d) {
        uint32_t h = hash((int)(seed * 97 + idx * 31));
        int roll = (int)(h % 10);
        float lane_x = (float)(RIVER_L + 66 + (int)((h >> 6) % (RIVER_R - RIVER_L - 132)));
        if (roll < 4) {
            /* Slalom gate (twin buoys) */
            add_obs(OBS_GATE, lane_x, d, 42.0f, 1.5f);
        } else if (roll < 7) {
            /* Fast current boost chute */
            add_obs(OBS_CHUTE, lane_x, d, 38.0f, 14.0f);
            d += 6.0f;
        } else {
            /* Floating log hazard */
            add_obs(OBS_LOG, lane_x, d, 30.0f, 1.4f);
        }
        d += (G.mode == MODE_SLALOM) ? 16.0f : 19.0f;
        idx++;
    }
}

/* ---------- simulation helpers ---------- */

static inline float speed_frac(float v)
{
    return clampf(v / VTOP, 0.0f, 1.0f);
}

static inline float ideal_interval(float s)
{
    return 1.1f - 0.5f * s;
}

static inline float stroke_eff(float s)
{
    return 0.55f + 0.45f * s;
}

static inline float pull_time(float s)
{
    return 0.45f - 0.30f * s;
}

static void add_pull(boat_t *b, float gain)
{
    b->pull_left += gain;
    b->pull_rate = b->pull_left / pull_time(speed_frac(b->v));
}

static void set_msg(const char *m, uint16_t c)
{
    G.msg = m;
    G.msg_col = c;
    G.msg_t = 0.78f;
}

static void set_zone_msg(const char *m, uint16_t c)
{
    G.zone_msg = m;
    G.zone_msg_col = c;
    G.zone_msg_t = 1.8f;
}

static void init_boat(boat_t *b, float x)
{
    memset(b, 0, sizeof(*b));
    b->x = x;
    b->last_t = -10.0f;
    b->fin = -1.0f;
}

static void reset_race(void)
{
    const bool steering_mode = (G.mode == MODE_SLALOM || G.mode == MODE_ENDLESS);
    init_boat(&G.me, steering_mode ? 240.0f : LANE_ME);
    init_boat(&G.cpu, LANE_CPU);
    G.cam = 0.0f;
    G.shake_t = 0.0f;
    G.race_t = 0.0f;
    G.combo = 0;
    G.best_combo = 0;
    G.strokes_total = 0;
    G.strokes_perfect = 0;
    G.max_speed = 0.0f;
    G.surge_charge = 0;
    G.surge_t = 0.0f;
    G.first_stroke_done = false;
    G.false_start = false;
    G.false_pen_t = 0.0f;
    G.new_record = false;
    G.msg = NULL;
    G.msg_t = 0.0f;
    G.zone_msg = NULL;
    G.zone_msg_t = 0.0f;
    G.last_zone = ZONE_CALM;
    G.winner = 0;
    G.rival = rival_for_level(G.level);
    G.cpu_next = 0.35f;
    G.cpu_side = 1;
    G.th_stage = 0;
    G.deep_t = 0.0f;
    G.wave_d = -14.0f;
    G.wave_v = 2.4f;
    G.endless_cp = 0;
    G.rapids_haptic_t = 0.0f;
    G.rec_len = 0;
    G.rec_next_t = 0.0f;
    G.net_tx_t = 0.0f;

    memset(s_part, 0, sizeof(s_part));
    memset(s_ring, 0, sizeof(s_ring));
    memset(s_obs, 0, sizeof(s_obs));

    if (G.mode == MODE_SLALOM) {
        generate_segment_obs(20.0f, RACE_LEN - 14.0f, (uint32_t)G.level + 7u);
    } else if (G.mode == MODE_ENDLESS) {
        G.next_obs_d = 22.0f;
        generate_segment_obs(22.0f, 140.0f, 42u);
        G.next_obs_d = 140.0f;
    }
}

static void start_countdown(void)
{
    reset_race();
    G.st = ST_COUNT;
    G.t = 0.0f;
    G.cal_sum = 0.0f;
    G.cal_pitch_sum = 0.0f;
    G.cal_n = 0;
    G.menu_strokes = 0;
    G.menu_side = 0;
    G.cue = 0;
    audio_set_water_level(0.0f);
    audio_play(SND_COUNTDOWN, 1.0f);
}

static void enter_title(void)
{
    if (net_active()) {
        net_stop();
    }
    reset_race();
    G.st = ST_TITLE;
    G.t = 0.0f;
    G.menu_strokes = 0;
    G.menu_side = 0;
    audio_set_water_level(0.0f);
}

static int countdown_number(float t)
{
    return t < CUE_2 ? 3 : (t < CUE_1 ? 2 : 1);
}

static void trigger_surge(void)
{
    if (G.surge_charge < SURGE_NEED || G.surge_t > 0.0f) {
        return;
    }
    G.surge_charge = 0;
    G.surge_t = SURGE_DUR;
    set_msg("HYDRO SURGE!", C_GOLD);
    board_haptic_rumble(550, 0.95f);
    audio_tone(360.0f, 1180.0f, 340, 0.70f);
    spawn_splash(G.me.x - 24.0f, G.me.d - 1.5f, -1.0f, C_GOLD, 8);
    spawn_splash(G.me.x + 24.0f, G.me.d - 1.5f, 1.0f, C_GOLD, 8);
}

static void player_stroke(int side, bool same_side_steer)
{
    boat_t *b = &G.me;
    const float s = speed_frac(b->v);
    const float dt = G.race_t - b->last_t;
    const float r = dt / ideal_interval(s);
    const int pull_ms = (int)(550 - 480 * s);

    /* Gyro snap bonus: crisp intentional wrist flick adds up to +10% stroke power. */
    float snap_mult = 1.0f;
    float abs_gyro = fabsf(G.gyro_roll);
    if (abs_gyro > 75.0f) {
        snap_mult = 1.0f + clampf((abs_gyro - 75.0f) / 220.0f, 0.0f, 0.10f);
    }

    float pw = 0.8f;
    bool is_perfect = false;

    /* Hull yaw wiggle: paddling on left pushes bow right (and vice versa). */
    b->yaw_v += (float)(-side) * (1.25f + 0.45f * snap_mult);

    /* Real kayak steering on Slalom / Endless when repeating the same side. */
    if (same_side_steer && (G.mode == MODE_SLALOM || G.mode == MODE_ENDLESS)) {
        b->vx += (float)(-side) * 145.0f;
        pw = 0.65f;
        set_msg(side < 0 ? "CARVE RIGHT" : "CARVE LEFT", C_CYAN);
        board_haptic_pull(pull_ms / 2, 0.65f);
        audio_play_pitch(SND_SPLASH, 0.65f, 0.96f + frand() * 0.14f);
        add_pull(b, K_STROKE * pw * stroke_eff(s));
        b->last_t = G.race_t;
        b->side = side;
        spawn_splash(b->x + side * BLADE_X, b->d, (float)side, C_CYAN, 7);
        spawn_ring(b->x + side * BLADE_X, b->d, 26.0f, C_CYAN);
        return;
    }

    G.strokes_total++;

    /* Rocket Start check on the very first stroke after ROW! */
    if (!G.first_stroke_done) {
        G.first_stroke_done = true;
        if (!G.false_start && G.race_t <= 0.35f) {
            pw = 1.35f;
            is_perfect = true;
            G.combo = 2;
            G.strokes_perfect++;
            G.surge_charge = G.surge_charge < SURGE_NEED ? G.surge_charge + 1 : SURGE_NEED;
            set_msg("ROCKET START!", C_GOLD);
            board_haptic_rumble(320, 1.0f);
            audio_tone(523.25f, 1046.5f, 260, 0.72f);
            audio_play_pitch(SND_SPLASH, 1.0f, 1.12f);
            add_pull(b, K_STROKE * pw * 1.15f);
            b->last_t = G.race_t;
            b->side = side;
            spawn_splash(b->x + side * BLADE_X, b->d, (float)side, C_GOLD, 12);
            spawn_ring(b->x + side * BLADE_X, b->d, 34.0f, C_GOLD);
            return;
        }
    }

    if (G.false_pen_t > 0.0f) {
        pw = 0.35f;
        set_msg("STUMBLE!", C_RED);
        board_haptic_pull(100, 0.4f);
    } else if (dt > 2.5f) {
        pw = 0.85f;
        set_msg("PULL!", C_WHITE);
        G.combo = 0;
        board_haptic_pull(pull_ms, 1.0f);
    } else if (r < 0.40f) {
        pw = 0.25f;
        set_msg("TOO FAST", C_ORANGE);
        G.combo = 0;
        board_haptic_pull(pull_ms / 4, 0.25f);
    } else if (r < 0.70f) {
        pw = 0.75f;
        set_msg("GOOD", C_LBLUE);
        board_haptic_pull(pull_ms * 3 / 4, 0.7f);
    } else if (r <= 1.35f) {
        pw = 1.0f;
        is_perfect = true;
        G.combo++;
        G.strokes_perfect++;
        if (G.combo > G.best_combo) G.best_combo = G.combo;
        if (G.surge_t <= 0.0f && G.surge_charge < SURGE_NEED) {
            G.surge_charge++;
            if (G.surge_charge == SURGE_NEED) {
                audio_tone(659.25f, 1318.5f, 220, 0.65f);
            }
        }
        set_msg(snap_mult > 1.05f ? "PERFECT!" : "PERFECT", C_GREEN);
        board_haptic_pull(pull_ms, 1.0f);
        /* Musical ascending combo chime! */
        int note_idx = G.combo - 1;
        if (note_idx > 9) note_idx = 9;
        float note = s_combo_notes[note_idx];
        audio_tone(note, note * 1.03f, 95, 0.34f);
    } else if (r <= 2.0f) {
        pw = 0.8f;
        set_msg("GOOD", C_LBLUE);
        board_haptic_pull(pull_ms * 3 / 4, 0.8f);
    } else {
        pw = 0.6f;
        set_msg("TOO SLOW", C_ORANGE);
        G.combo = 0;
        board_haptic_pull(pull_ms, 0.6f);
    }

    float mult = 1.0f + 0.03f * (G.combo > 10 ? 10 : G.combo);
    add_pull(b, K_STROKE * pw * mult * snap_mult * stroke_eff(s));

    /* Slightly varied splash pitch so strokes never sound repetitive. */
    float pitch = (0.93f + frand() * 0.14f) + (is_perfect ? 0.04f : 0.0f) + 0.06f * s;
    audio_play_pitch(SND_SPLASH, (1.0f - 0.42f * s) * (0.6f + 0.4f * pw), pitch);

    b->last_t = G.race_t;
    b->side = side;

    uint16_t scol = (G.surge_t > 0.0f || G.combo >= 5) ? C_GOLD : C_FOAM;
    spawn_splash(b->x + side * BLADE_X, b->d, (float)side, scol, is_perfect ? 9 : 6);
    spawn_ring(b->x + side * BLADE_X, b->d, is_perfect ? 32.0f : 24.0f, scol);
}

static void cpu_update(float dt)
{
    boat_t *b = &G.cpu;
    if (G.mode == MODE_2P) {
        /* Smoothly interpolate remote peer telemetry. */
        net_get_peer(&G.peer);
        b->d += (G.peer.d - b->d) * fminf(1.0f, dt * 14.0f);
        b->v = G.peer.v;
        b->paddle += (G.peer.paddle - b->paddle) * fminf(1.0f, dt * 14.0f);
        b->yaw += (G.peer.yaw - b->yaw) * fminf(1.0f, dt * 14.0f);
        if (b->fin < 0.0f && G.peer.fin >= 0.0f) {
            b->fin = G.peer.fin;
        }
        return;
    }

    if (G.mode != MODE_SPRINT) {
        return;
    }

    if (G.race_t >= G.cpu_next && (b->fin < 0.0f || G.race_t - b->fin < 1.5f)) {
        const float s = speed_frac(b->v);
        const int li = G.level < 1 ? 0 : (G.level > MAX_LEVEL ? MAX_LEVEL - 1 : G.level - 1);
        float tempo = s_ladder[li][0];
        float power = s_ladder[li][1];
        float prog = clampf(b->d / RACE_LEN, 0.0f, 1.0f);

        /* Rival personality pacing curves */
        if (G.rival == RIVAL_SPRINTER) {
            if (prog < 0.35f) {
                tempo *= 0.90f;
                power *= 1.10f;
            } else if (prog > 0.70f) {
                tempo *= 1.08f;
                power *= 0.92f;
            }
        } else if (G.rival == RIVAL_CLOSER) {
            if (prog < 0.45f) {
                tempo *= 1.07f;
                power *= 0.94f;
            } else if (prog > 0.62f) {
                tempo *= 0.88f;
                power *= 1.11f;
            }
        }

        float gap = b->d - G.me.d;
        if (gap > 14.0f) {
            power *= 0.92f;
        } else if (gap < -14.0f) {
            power *= 1.06f;
        }

        float interval = ideal_interval(s) * tempo;
        add_pull(b, K_STROKE * power * stroke_eff(s));
        G.cpu_side = -G.cpu_side;
        b->yaw_v += (float)(-G.cpu_side) * 1.15f;
        spawn_splash(b->x + G.cpu_side * BLADE_X, b->d, (float)G.cpu_side, C_FOAM, 6);
        spawn_ring(b->x + G.cpu_side * BLADE_X, b->d, 24.0f, C_LBLUE);

        audio_play_pitch(SND_SPLASH, 0.28f * clampf(1.0f - fabsf(gap) / 18.0f, 0.0f, 1.0f), 0.90f + frand() * 0.14f);
        G.cpu_next = G.race_t + interval + (frand() - 0.5f) * 0.12f;
    }
    b->paddle += (G.cpu_side * 0.8f - b->paddle) * fminf(1.0f, dt * 12.0f);
}

static void physics(boat_t *b, float dt, bool is_player)
{
    if (b->pull_left > 0.0f) {
        float a = fminf(b->pull_left, b->pull_rate * dt);
        b->v += a;
        b->pull_left -= a;
    }

    /* River zone physics (rapids tailwind / headwind extra drag). */
    zone_t z = zone_at(b->d);
    float drag_scale = 1.0f;
    if (z == ZONE_RAPIDS) {
        b->v += 0.35f * dt;
    } else if (z == ZONE_HEADWIND) {
        drag_scale = 1.14f;
    }

    if (is_player && G.surge_t > 0.0f) {
        b->v += 1.9f * dt;
        drag_scale *= 0.72f;
    }
    if (is_player && G.false_pen_t > 0.0f) {
        drag_scale *= 2.0f;
    }

    b->v -= (DRAG_Q * b->v * b->v + DRAG_L * b->v) * drag_scale * dt;
    float vmax = (is_player && G.surge_t > 0.0f) ? VMAX_SURGE : VMAX;
    b->v = clampf(b->v, 0.0f, vmax);
    b->d += b->v * dt;

    /* Damped spring yaw oscillation so kayak noses realistically with each stroke. */
    b->yaw_v += (-42.0f * b->yaw - 9.0f * b->yaw_v) * dt;
    b->yaw = clampf(b->yaw + b->yaw_v * dt, -0.22f, 0.22f);

    /* Lateral steering physics for Slalom / Endless. */
    if (is_player && (G.mode == MODE_SLALOM || G.mode == MODE_ENDLESS)) {
        b->x += b->vx * dt;
        b->vx *= 1.0f - fminf(1.0f, dt * 3.8f);
        float min_x = RIVER_L + 36.0f;
        float max_x = RIVER_R - 36.0f;
        if (b->x < min_x) {
            b->x = min_x;
            b->vx = fabsf(b->vx) * 0.3f;
        } else if (b->x > max_x) {
            b->x = max_x;
            b->vx = -fabsf(b->vx) * 0.3f;
        }
    }
}

static void update_obstacles(float dt)
{
    if (G.mode != MODE_SLALOM && G.mode != MODE_ENDLESS) {
        return;
    }

    /* Stream fresh obstacles ahead in Endless mode. */
    if (G.mode == MODE_ENDLESS && G.me.d + 90.0f > G.next_obs_d) {
        /* Recycle obstacles well behind the camera. */
        for (int i = 0; i < NOBS; i++) {
            if (s_obs[i].kind != OBS_NONE && s_obs[i].d + s_obs[i].len < G.cam - 20.0f) {
                s_obs[i].kind = OBS_NONE;
            }
        }
        generate_segment_obs(G.next_obs_d, G.next_obs_d + 80.0f, (uint32_t)(G.next_obs_d * 3.0f));
        G.next_obs_d += 80.0f;
    }

    for (int i = 0; i < NOBS; i++) {
        obs_t *o = &s_obs[i];
        if (o->kind == OBS_NONE) continue;

        if (o->kind == OBS_CHUTE) {
            if (G.me.d >= o->d && G.me.d <= o->d + o->len && fabsf(G.me.x - o->x) < o->hw) {
                G.me.v = fminf(VMAX_SURGE, G.me.v + 1.65f * dt);
                if (!o->hit) {
                    o->hit = true;
                    set_msg("CURRENT BOOST!", C_CYAN);
                    audio_tone(440.0f, 880.0f, 180, 0.45f);
                    board_haptic_rumble(240, 0.55f);
                }
            }
        } else if (o->kind == OBS_GATE) {
            if (!o->hit && G.me.d >= o->d && G.me.d <= o->d + 3.0f) {
                if (fabsf(G.me.x - o->x) < o->hw) {
                    o->hit = true;
                    G.me.v = fminf(VMAX_SURGE, G.me.v + 0.9f);
                    G.combo++;
                    if (G.combo > G.best_combo) G.best_combo = G.combo;
                    set_msg("GATE +SPEED!", C_GREEN);
                    audio_tone(660.0f, 1100.0f, 140, 0.55f);
                    board_vibrate(60);
                    spawn_ring(G.me.x, G.me.d, 38.0f, C_GREEN);
                }
            }
        } else if (o->kind == OBS_LOG) {
            if (!o->hit && fabsf(G.me.d - o->d) < 2.2f && fabsf(G.me.x - o->x) < (o->hw + 12.0f)) {
                o->hit = true;
                G.me.v *= 0.45f;
                G.combo = 0;
                G.shake_t = 0.35f;
                G.me.yaw_v += (G.me.x < o->x ? -3.0f : 3.0f);
                set_msg("LOG HIT!", C_RED);
                audio_tone(190.0f, 75.0f, 220, 0.75f);
                board_haptic_rumble(280, 1.0f);
                spawn_splash(G.me.x, G.me.d + 1.5f, 0.0f, C_FOAM, 12);
            }
        }
    }
}

static void read_imu(float dt)
{
    float ax, ay, az, gx, gy, gz;
    if (board_imu_read_all(&ax, &ay, &az, &gx, &gy, &gz)) {
        G.ax = ax;
        G.ay = ay;
        G.az = az;
        G.gx = gx;
        G.gy = gy;
        G.gz = gz;
        float g = sqrtf(ax * ax + ay * ay + az * az);
        if (g > 0.3f) {
            float raw_roll = TILT_SIGN * (TILT_AXIS ? ay : ax) / g;
            float raw_pitch = (TILT_AXIS ? ax : ay) / g;
            G.tilt += (raw_roll - G.tilt) * fminf(1.0f, dt * 16.0f);
            G.pitch += (raw_pitch - G.pitch) * fminf(1.0f, dt * 10.0f);
        }
        /* Roll angular velocity aligned with tilt axis */
        float raw_groll = TILT_AXIS ? gx : gy;
        G.gyro_roll += (raw_groll - G.gyro_roll) * fminf(1.0f, dt * 18.0f);
    }
}

/* Returns -1/1 for a new stroke, 0 otherwise. Sets *same_side if repeating side in steering modes. */
static int detect_stroke(float rel, int last_side, bool btn_ai, bool btn_boot, bool *same_side)
{
    if (same_side) *same_side = false;

    /* Without IMU, AI = right paddle, BOOT = left paddle (or alternate if only one is tapped). */
    if (!G.imu_ok) {
        if (btn_ai && btn_boot) return last_side == -1 ? 1 : -1;
        if (btn_ai) {
            if (same_side && last_side == 1) *same_side = true;
            return 1;
        }
        if (btn_boot) {
            if (same_side && last_side == -1) *same_side = true;
            return -1;
        }
    } else if (G.st == ST_TITLE || G.st == ST_LOBBY) {
        if (btn_ai) return last_side == -1 ? 1 : -1;
    }

    const float th = tilt_th();
    if (rel < -th && last_side != -1) {
        return -1;
    }
    if (rel > th && last_side != 1) {
        return 1;
    }

    /* In Slalom / Endless, dipping extra deep past 1.45*th after 0.45s on the SAME side carves! */
    if (same_side && (G.mode == MODE_SLALOM || G.mode == MODE_ENDLESS) && (G.race_t - G.me.last_t) > 0.45f) {
        float deep = fminf(0.75f, th * 1.45f);
        if (rel < -deep && last_side == -1) {
            *same_side = true;
            return -1;
        }
        if (rel > deep && last_side == 1) {
            *same_side = true;
            return 1;
        }
    }
    return 0;
}

static void save_finish_records(void)
{
    bool dirty = false;
    if (G.mode == MODE_SPRINT && G.me.fin >= 0.0f) {
        uint32_t ms = (uint32_t)lroundf(G.me.fin * 1000.0f);
        if (G.winner == 1 && G.level < MAX_LEVEL && G.level + 1 > G.save.best_level) {
            G.save.best_level = G.level + 1;
            dirty = true;
        }
        if (G.save.best_sprint_ms == 0 || ms < G.save.best_sprint_ms) {
            G.save.best_sprint_ms = ms;
            G.new_record = true;
            /* Save Ghost Kayak trajectory! */
            if (G.rec_len >= 2) {
                G.save.ghost_len = (uint16_t)G.rec_len;
                memcpy(G.save.ghost_dm, G.rec_dm, (size_t)G.rec_len * sizeof(uint16_t));
            }
            dirty = true;
        }
    } else if (G.mode == MODE_SLALOM && G.me.fin >= 0.0f) {
        uint32_t ms = (uint32_t)lroundf(G.me.fin * 1000.0f);
        if (G.save.best_slalom_ms == 0 || ms < G.save.best_slalom_ms) {
            G.save.best_slalom_ms = ms;
            G.new_record = true;
            dirty = true;
        }
    } else if (G.mode == MODE_ENDLESS) {
        uint32_t dm = (uint32_t)lroundf(G.me.d);
        if (dm > G.save.best_endless_m) {
            G.save.best_endless_m = dm;
            G.new_record = true;
            dirty = true;
        }
    }
    if (dirty) {
        storage_save(&G.save);
    }
}

static void update(float dt)
{
    G.t += dt;
    read_imu(dt);
    float rel = G.tilt - G.center;
    bool btn_ai = board_btn_ai_pressed();
    bool btn_boot = board_btn_boot_pressed();

    /* Touch is read by the app (app.c) and handed in through ev_kayak.update(). */

    switch (G.st) {
    case ST_TITLE: {
        /* Slowly follow player's natural holding posture. */
        G.center += (G.tilt - G.center) * fminf(1.0f, dt * 0.5f);
        G.pitch_center += (G.pitch - G.pitch_center) * fminf(1.0f, dt * 0.5f);

        /* Tap the mode pill or SETTINGS (or press BOOT) to open the settings menu. */
        if (tapped(T_MODE_X, T_MODE_Y, T_MODE_W, T_MODE_H) || tapped(T_SET_X, T_SET_Y, T_SET_W, T_SET_H) || btn_boot) {
            tap_feedback();
            G.st = ST_SETTINGS;
            G.t = 0.0f;
            G.menu_strokes = 0;
            G.menu_side = 0;
            break;
        }

        int s = detect_stroke(rel, G.menu_side, btn_ai, false, NULL);
        if (s) {
            G.menu_side = s;
            G.menu_strokes++;
            board_vibrate(22);
            audio_play_pitch(SND_SPLASH, 0.5f, 0.95f + 0.1f * (float)G.menu_strokes);
        }
        if (G.menu_strokes >= 2) {
            if (G.mode == MODE_2P) {
                G.st = ST_LOBBY;
                G.t = 0.0f;
                G.lobby_ready = false;
                G.menu_strokes = 0;
                G.menu_side = 0;
                net_start();
                net_reset_race();
            } else {
                start_countdown();
            }
        }
        break;
    }

    case ST_SETTINGS: {
        G.center += (G.tilt - G.center) * fminf(1.0f, dt * 0.5f);
        for (int m = 0; m < MODE_COUNT; m++) {
            const int b = B_SPRINT + m;
            if (tapped(s_btn[b].x, s_btn[b].y, s_btn[b].w, s_btn[b].h) && G.mode != (mode_t)m) {
                G.mode = (mode_t)m;
                tap_feedback();
            }
        }
        if (tapped(s_btn[B_LVL_DN].x, s_btn[B_LVL_DN].y, s_btn[B_LVL_DN].w, s_btn[B_LVL_DN].h) && G.level > 1) {
            G.level--;
            tap_feedback();
        }
        if (tapped(s_btn[B_LVL_UP].x, s_btn[B_LVL_UP].y, s_btn[B_LVL_UP].w, s_btn[B_LVL_UP].h) && G.level < MAX_LEVEL) {
            G.level++;
            tap_feedback();
        }
        if (tapped(s_btn[B_BUZZ].x, s_btn[B_BUZZ].y, s_btn[B_BUZZ].w, s_btn[B_BUZZ].h)) {
            bool on = !board_haptics_enabled();
            board_haptics_enable(on);
            G.save.haptics_on = on;
            storage_save(&G.save);
            tap_feedback();
        }
        if (tapped(s_btn[B_SOUND].x, s_btn[B_SOUND].y, s_btn[B_SOUND].w, s_btn[B_SOUND].h)) {
            bool on = !audio_enabled();
            audio_enable(on);
            G.save.audio_on = on;
            storage_save(&G.save);
            tap_feedback();
        }
        if (tapped(s_btn[B_DONE].x, s_btn[B_DONE].y, s_btn[B_DONE].w, s_btn[B_DONE].h) || btn_boot) {
            tap_feedback();
            enter_title();   /* rebuilds the river for the chosen mode */
        }
        break;
    }

    case ST_LOBBY: {
        G.center += (G.tilt - G.center) * fminf(1.0f, dt * 0.5f);
        if (btn_boot || tapped(T_MENU_X, T_MENU_Y, T_MENU_W, T_MENU_H)) {
            enter_title();
            break;
        }
        net_get_peer(&G.peer);
        int s = detect_stroke(rel, G.menu_side, btn_ai, false, NULL);
        if (s && G.peer.connected && !G.lobby_ready) {
            G.menu_side = s;
            G.lobby_ready = true;
            board_vibrate(50);
            audio_tone(587.33f, 880.0f, 150, 0.55f);
        }
        G.net_tx_t += dt;
        bool go = G.peer.connected && G.lobby_ready && G.peer.peer_ready && G.peer.is_host;
        if (G.net_tx_t >= 0.08f) {
            G.net_tx_t = 0.0f;
            net_send_lobby(G.lobby_ready, go);
        }
        if (go || (G.peer.connected && G.peer.race_start)) {
            net_send_lobby(true, true);
            start_countdown();
        }
        break;
    }

    case ST_COUNT: {
        G.cal_sum += G.tilt;
        G.cal_pitch_sum += G.pitch;
        G.cal_n++;

        /* Detect False Start if player jerks past threshold during "1". */
        if (!G.false_start && G.t > CUE_1 + 0.25f && G.t < CUE_ROW - 0.04f) {
            if (fabsf(rel) > TILT_TH_START * 1.35f) {
                G.false_start = true;
                G.false_pen_t = 0.65f;
                set_msg("FALSE START!", C_RED);
                board_vibrate(140);
                audio_tone(220.0f, 130.0f, 220, 0.65f);
            }
        }

        int shown = 4 - countdown_number(G.t);
        if (shown > G.cue) {
            G.cue = shown;
            board_vibrate(32);
        }
        if (G.t >= CUE_ROW) {
            G.center = G.cal_n ? G.cal_sum / G.cal_n : G.tilt;
            G.pitch_center = G.cal_n ? G.cal_pitch_sum / G.cal_n : G.pitch;
            G.st = ST_RACE;
            G.t = 0.0f;
            board_vibrate(150);
        }
        break;
    }

    case ST_RACE:
    case ST_FINISH: {
        G.race_t += dt;
        if (G.surge_t > 0.0f) {
            G.surge_t = fmaxf(0.0f, G.surge_t - dt);
        }
        if (G.false_pen_t > 0.0f) {
            G.false_pen_t = fmaxf(0.0f, G.false_pen_t - dt);
        }
        if (G.shake_t > 0.0f) {
            G.shake_t = fmaxf(0.0f, G.shake_t - dt);
        }

        /* Hydro Surge trigger: forward pitch lean OR AI button press when charged. */
        if (G.st == ST_RACE && G.surge_charge >= SURGE_NEED && G.surge_t <= 0.0f) {
            bool pitch_fwd = G.imu_ok && ((G.pitch - G.pitch_center) < -0.26f);
            if (pitch_fwd || btn_ai) {
                trigger_surge();
                btn_ai = false;
            }
        }

        bool same_side = false;
        int s = detect_stroke(rel, G.me.side, btn_ai, btn_boot, &same_side);
        if (s) {
            player_stroke(s, same_side);
            if (G.st == ST_FINISH && G.t > 2.2f) {
                G.menu_strokes++;
            }
        }

        /* Decathlon event: once you're over the line, any tap/button hands the time back. */
        if (G.st == ST_FINISH && G.me.fin >= 0.0f && G.race_t - G.me.fin > 1.2f &&
                (G.tap || btn_boot || btn_ai || G.menu_strokes >= 2)) {
            G.done = true;
            break;
        }
        if (G.st == ST_FINISH && G.t > 1.2f) {
            if (btn_boot || tapped(T_MENU_X, T_MENU_Y, T_MENU_W, T_MENU_H)) {
                enter_title();
                break;
            }
            if (G.t > 2.2f && (G.menu_strokes >= 3 || btn_ai)) {
                if ((G.mode == MODE_SPRINT || G.mode == MODE_SLALOM) && G.winner == 1 && G.level < MAX_LEVEL) {
                    G.level++;
                }
                if (G.mode == MODE_2P) {
                    G.st = ST_LOBBY;
                    G.t = 0.0f;
                    G.lobby_ready = false;
                    net_reset_race();
                } else {
                    start_countdown();
                }
                break;
            }
        }

        /* Subtle continuous lean steering in Slalom & Endless so carving feels intuitive. */
        if (G.st == ST_RACE && (G.mode == MODE_SLALOM || G.mode == MODE_ENDLESS)) {
            G.me.vx += clampf(rel, -0.7f, 0.7f) * (150.0f + 22.0f * G.me.v) * dt;
        }

        cpu_update(dt);
        physics(&G.me, dt, true);
        if (G.mode == MODE_SPRINT) {
            physics(&G.cpu, dt, false);
        }
        update_obstacles(dt);

        if (G.me.v > G.max_speed) G.max_speed = G.me.v;

        /* Speed + rapids reactive water rush audio. */
        zone_t cur_zone = zone_at(G.me.d);
        float water_lvl = clampf(G.me.v / VMAX, 0.0f, 1.0f) * 0.65f;
        if (cur_zone == ZONE_RAPIDS) water_lvl += 0.25f;
        if (G.surge_t > 0.0f) water_lvl = 1.0f;
        audio_set_water_level(G.st == ST_RACE ? water_lvl : water_lvl * 0.35f);

        /* Periodic light haptic water rumble when slicing through Rapids! */
        if (G.st == ST_RACE && cur_zone == ZONE_RAPIDS) {
            G.rapids_haptic_t -= dt;
            if (G.rapids_haptic_t <= 0.0f) {
                G.rapids_haptic_t = 0.85f;
                board_haptic_rumble(140, 0.32f);
            }
        }

        /* Zone transition announcements */
        if (G.st == ST_RACE && cur_zone != G.last_zone && G.me.d > 10.0f) {
            G.last_zone = cur_zone;
            if (cur_zone == ZONE_RAPIDS) {
                set_zone_msg("WHITEWATER RAPIDS!", C_CYAN);
                audio_tone(420.0f, 640.0f, 160, 0.45f);
            } else if (cur_zone == ZONE_HEADWIND) {
                set_zone_msg("HEADWIND CHOP!", C_ORANGE);
                audio_tone(380.0f, 290.0f, 180, 0.45f);
            } else if (cur_zone == ZONE_STADIUM) {
                set_zone_msg("FINAL SPRINT!", C_GOLD);
                audio_tone(523.25f, 783.99f, 200, 0.55f);
            }
        }

        float target = clampf(rel / (tilt_th() * 1.5f), -1.0f, 1.0f);
        G.me.paddle += (target - G.me.paddle) * fminf(1.0f, dt * 20.0f);

        /* Record ghost trajectory every 0.5s in Sprint mode. */
        if (G.mode == MODE_SPRINT && G.st == ST_RACE && G.race_t >= G.rec_next_t && G.rec_len < GHOST_MAX_SAMPLES) {
            G.rec_dm[G.rec_len++] = (uint16_t)clampf(G.me.d * 10.0f, 0.0f, 65000.0f);
            G.rec_next_t += GHOST_DT;
        }

        /* Broadcast 2P telemetry at 20 Hz. */
        if (G.mode == MODE_2P) {
            G.net_tx_t += dt;
            if (G.net_tx_t >= 0.05f) {
                G.net_tx_t = 0.0f;
                net_send_state(G.me.d, G.me.v, G.me.paddle, G.me.yaw, G.me.fin);
            }
        }

        int stage = (int)(clampf(G.me.d / RACE_LEN, 0.0f, 0.999f) * TILT_STAGES);
        if (G.st == ST_RACE && G.mode != MODE_ENDLESS && stage > G.th_stage) {
            G.th_stage = stage;
            G.deep_t = 1.6f;
            board_vibrate(85);
        }

        /* Finish conditions per mode */
        if (G.mode == MODE_ENDLESS) {
            /* Chase wave accelerates gradually as you progress. */
            G.wave_v = fminf(5.35f, 2.35f + G.me.d * 0.0085f);
            if (G.me.d - G.wave_d > 30.0f) {
                G.wave_d = G.me.d - 30.0f;
            }
            G.wave_d += G.wave_v * dt;

            int cp = (int)(G.me.d / 50.0f);
            if (G.st == ST_RACE && cp > G.endless_cp) {
                G.endless_cp = cp;
                set_zone_msg("CHECKPOINT!", C_GREEN);
                audio_tone(587.33f, 880.0f, 180, 0.55f);
            }
            if (G.st == ST_RACE && G.wave_d >= G.me.d - 2.2f) {
                G.me.fin = G.race_t;
                G.winner = 1;
                G.st = ST_FINISH;
                G.t = 0.0f;
                G.menu_strokes = 0;
                save_finish_records();
                board_haptic_rumble(420, 1.0f);
                audio_play(SND_HORN, 0.5f);
                if (G.new_record) spawn_confetti();
            }
        } else {
            if (G.me.fin < 0.0f && G.me.d + BOW >= RACE_LEN) {
                G.me.fin = G.race_t;
                if (!G.winner) G.winner = 1;
            }
            if ((G.mode == MODE_SPRINT || G.mode == MODE_2P) && G.cpu.fin < 0.0f && G.cpu.d + BOW >= RACE_LEN) {
                G.cpu.fin = G.race_t;
                if (!G.winner) G.winner = 2;
            }
            if (G.st == ST_RACE && G.winner) {
                G.st = ST_FINISH;
                G.t = 0.0f;
                G.menu_strokes = 0;
                save_finish_records();
                board_vibrate(G.winner == 1 ? 400 : 150);
                audio_play(SND_HORN, G.winner == 1 ? 0.55f : 0.3f);
                if (G.winner == 1) {
                    /* Victory arpeggio + confetti! */
                    audio_tone(523.25f, 1046.5f, 320, 0.55f);
                    spawn_confetti();
                }
            }
        }
        break;
    }
    }

    /* Update particles */
    for (int i = 0; i < NPART; i++) {
        part_t *p = &s_part[i];
        if (p->life > 0.0f) {
            p->life -= dt;
            p->x += p->vx * dt;
            p->d += p->vd * dt;
            if (!p->screen_space) {
                p->vx *= 1.0f - fminf(1.0f, dt * 4.0f);
            }
        }
    }

    /* Update expanding oar-dip rings */
    for (int i = 0; i < NRING; i++) {
        ring_t *r = &s_ring[i];
        if (r->life > 0.0f) {
            r->life -= dt;
            float prog = 1.0f - (r->life / r->max_life);
            r->r = 4.0f + (r->max_r - 4.0f) * prog;
        }
    }

    if (G.msg_t > 0.0f) G.msg_t -= dt;
    if (G.zone_msg_t > 0.0f) G.zone_msg_t -= dt;
    if (G.deep_t > 0.0f) G.deep_t -= dt;
    G.cam = G.me.d;
}

/* ---------- rendering ---------- */

static void draw_world(void)
{
    int shake_x = (G.shake_t > 0.0f) ? (int)(sinf(G.race_t * 65.0f) * 6.0f * (G.shake_t / 0.35f)) : 0;
    int rl = RIVER_L + shake_x;
    int rr = RIVER_R + shake_x;

    gfx_fill_rect(0, 0, rl - 6, LCD_H, C_GRASS);
    gfx_fill_rect(rl - 6, 0, 6, LCD_H, C_SAND);

    /* Depth-shaded water channel: lighter shallows, rich main water, deeper centre. */
    zone_t z = zone_at(G.cam);
    uint16_t main_w = (z == ZONE_RAPIDS) ? C_RAPIDS : C_WATER;
    gfx_fill_rect(rl, 0, rr - rl, LCD_H, C_WATER_SHAL);
    gfx_fill_rect(rl + 18, 0, rr - rl - 36, LCD_H, main_w);
    gfx_fill_rect(rl + 62, 0, rr - rl - 124, LCD_H, C_WATER_DEEP);

    gfx_fill_rect(rr, 0, 6, LCD_H, C_SAND);
    gfx_fill_rect(rr + 6, 0, LCD_W - rr - 6, LCD_H, C_GRASS);

    float dmin = d_at(gfx_clip_y1()) - 2.0f;
    float dmax = d_at(gfx_clip_y0()) + 2.0f;

    /* Animated ripples & zone-specific water texture */
    for (int k = (int)floorf(dmin / 1.4f); k <= (int)ceilf(dmax / 1.4f); k++) {
        uint32_t h = hash(k);
        float kd = k * 1.4f;
        zone_t kz = zone_at(kd);
        int x = rl + 10 + (int)(h % (rr - rl - 44));
        int w = 12 + (int)((h >> 9) % 24);
        int sy = (int)sy_of(kd);
        if (kz == ZONE_RAPIDS) {
            /* Frothy whitewater streaks scrolling fast */
            int drift = (int)(fmodf(G.t * 28.0f + (float)(h & 31), 24.0f));
            gfx_fill_rect(x, sy + drift - 12, w + 8, 3, (h & 3) ? C_FOAM : C_CYAN);
        } else {
            gfx_fill_rect(x, sy, w, 2, C_RIPPLE);
        }
    }

    /* Diagonal wind streaks during Headwind Chop zone */
    if (z == ZONE_HEADWIND && (G.st == ST_RACE || G.st == ST_FINISH)) {
        for (int i = 0; i < 6; i++) {
            float wy = fmodf((float)i * 84.0f + G.race_t * 240.0f, (float)LCD_H);
            float wx = (float)rl + 20.0f + (float)((i * 73) % (rr - rl - 70));
            if (wy + 30 < gfx_clip_y0() || wy - 10 > gfx_clip_y1()) continue;
            gfx_line(wx, wy, wx - 16.0f, wy + 28.0f, 2.0f, C_LBLUE);
        }
    }

    /* Lane buoys in Sprint / 2P mode */
    if (G.mode == MODE_SPRINT || G.mode == MODE_2P) {
        for (int k = (int)floorf(dmin / 4.0f); k <= (int)ceilf(dmax / 4.0f); k++) {
            if (k < 0 || k * 4.0f > RACE_LEN) continue;
            gfx_fill_circle(BUOY_X + shake_x, sy_of(k * 4.0f), 5, (k & 1) ? C_RED : C_WHITE);
        }
    }

    /* Slalom / Endless obstacles: chutes, gates, logs */
    if (G.mode == MODE_SLALOM || G.mode == MODE_ENDLESS) {
        for (int i = 0; i < NOBS; i++) {
            const obs_t *o = &s_obs[i];
            if (o->kind == OBS_NONE) continue;
            float sy0 = sy_of(o->d + o->len);
            float sy1 = sy_of(o->d);
            if (sy1 + 25 < gfx_clip_y0() || sy0 - 25 > gfx_clip_y1()) continue;
            float ox = o->x + shake_x;

            if (o->kind == OBS_CHUTE) {
                int h_px = (int)(sy1 - sy0);
                gfx_fill_rect_alpha((int)(ox - o->hw), (int)sy0, (int)(o->hw * 2.0f), h_px, C_CYAN, 70);
                /* Animated chevrons pointing upriver */
                for (float cd = o->d + 1.5f; cd < o->d + o->len - 1.0f; cd += 3.0f) {
                    float csy = sy_of(cd) - fmodf(G.race_t * 45.0f, 24.0f);
                    if (csy < sy0 + 6 || csy > sy1 - 6) continue;
                    gfx_line(ox - 16.0f, csy + 8.0f, ox, csy - 6.0f, 3.0f, C_FOAM);
                    gfx_line(ox, csy - 6.0f, ox + 16.0f, csy + 8.0f, 3.0f, C_FOAM);
                }
            } else if (o->kind == OBS_GATE) {
                uint16_t gc = o->hit ? C_GOLD : C_GREEN;
                gfx_fill_rect_alpha((int)(ox - o->hw), (int)sy1 - 2, (int)(o->hw * 2.0f), 4, gc, 120);
                gfx_fill_circle(ox - o->hw, sy1, 8.0f, C_RED);
                gfx_fill_circle(ox - o->hw, sy1, 4.0f, C_WHITE);
                gfx_fill_circle(ox + o->hw, sy1, 8.0f, gc);
                gfx_fill_circle(ox + o->hw, sy1, 4.0f, C_WHITE);
            } else if (o->kind == OBS_LOG) {
                int lx = (int)(ox - o->hw);
                int ly = (int)sy1 - 8;
                int lw = (int)(o->hw * 2.0f);
                gfx_fill_rect_alpha(lx + 3, ly + 4, lw, 16, C_BLACK, 80);
                gfx_fill_rect(lx, ly, lw, 15, C_WOOD);
                gfx_fill_rect(lx + 4, ly + 3, lw - 8, 4, C_WOOD_L);
                gfx_fill_circle(ox - o->hw, sy1, 7.5f, C_WOOD_L);
                gfx_fill_circle(ox + o->hw, sy1, 7.5f, C_WOOD);
            }
        }
    }

    /* Distance markers every 50 m */
    int m_start = 50;
    int m_end = (G.mode == MODE_ENDLESS) ? ((int)(dmax / 50.0f) + 1) * 50 : (int)RACE_LEN - 1;
    for (int m = m_start; m <= m_end; m += 50) {
        float sy = sy_of((float)m);
        if (sy > gfx_clip_y0() - 25 && sy < gfx_clip_y1() + 25) {
            char buf[16];
            snprintf(buf, sizeof(buf), "%dM", m);
            gfx_fill_rect(rl, (int)sy, 32, 2, C_LBLUE);
            gfx_text(rl + 4, (int)sy - 18, buf, 2, C_LBLUE);
        }
    }

    /* Start line */
    gfx_fill_rect(rl, (int)sy_of(START_D) - 2, rr - rl, 4, C_WHITE);

    /* Finish line (not in Endless mode) */
    if (G.mode != MODE_ENDLESS) {
        float fy = sy_of(RACE_LEN);
        if (fy > gfx_clip_y0() - 80 && fy < gfx_clip_y1() + 40) {
            const int sq = 14;
            for (int i = 0; rl + i * sq < rr; i++) {
                for (int r = 0; r < 2; r++) {
                    int w = (rl + (i + 1) * sq > rr) ? rr - (rl + i * sq) : sq;
                    gfx_fill_rect(rl + i * sq, (int)fy - sq * 2 + r * sq, w, sq, ((i + r) & 1) ? C_BLACK : C_WHITE);
                }
            }
            gfx_fill_rect(rl - 10, (int)fy - 60, 5, 60, C_GREY);
            gfx_fill_rect(rr + 5, (int)fy - 60, 5, 60, C_GREY);
            const float fx[4] = {(float)(rl - 5), (float)(rl + 22), (float)(rl + 22), (float)(rl - 5)};
            const float fyv[4] = {fy - 60, fy - 52, fy - 46, fy - 40};
            gfx_fill_quad(fx, fyv, C_RED);
            gfx_text_c(240 + shake_x, (int)fy - 70, "FINISH", 4, C_WHITE);
        }
    }

    /* Roaring Chase Wave in Endless mode */
    if (G.mode == MODE_ENDLESS && (G.st == ST_RACE || G.st == ST_FINISH)) {
        float wy = sy_of(G.wave_d);
        if (wy < gfx_clip_y1() + 30) {
            int y_top = (int)wy;
            if (y_top < LCD_H) {
                gfx_fill_rect_alpha(rl, y_top, rr - rl, LCD_H - y_top, C_CYAN, 170);
                for (int x = rl + 12; x < rr - 12; x += 22) {
                    float bob = sinf(G.race_t * 10.0f + x * 0.08f) * 5.0f;
                    gfx_fill_circle((float)x, wy + bob, 13.0f, C_FOAM);
                }
            }
        }
    }
}

static void draw_rings(void)
{
    for (int i = 0; i < NRING; i++) {
        const ring_t *r = &s_ring[i];
        if (r->life <= 0.0f) continue;
        float sy = sy_of(r->d);
        if (sy + r->r + 4 < gfx_clip_y0() || sy - r->r - 4 > gfx_clip_y1()) continue;
        uint8_t a = (uint8_t)(clampf(r->life / r->max_life, 0.0f, 1.0f) * 190.0f);
        gfx_ring_alpha(r->x, sy, r->r, 2.5f, r->col, a);
    }
}

static void draw_trees_and_crowd(void)
{
    static const uint16_t crowd_cols[] = {C_RED, C_YELLOW, C_WHITE, C_CYAN, C_ORANGE, C_CLOSER};
    float dmin = d_at(gfx_clip_y1()) - 3.0f;
    float dmax = d_at(gfx_clip_y0()) + 3.0f;

    for (int k = (int)floorf(dmin / 3.5f); k <= (int)ceilf(dmax / 3.5f); k++) {
        float kd = k * 3.5f;
        bool stadium = (G.mode != MODE_ENDLESS && kd >= 150.0f && kd <= RACE_LEN + 10.0f);

        for (int side = 0; side < 2; side++) {
            uint32_t h = hash(k * 2 + 11 + side);
            if (stadium) {
                /* Cheering spectator dots & colorful banners lining the final 50 m! */
                float sy = sy_of(kd);
                float bx = side ? (float)(RIVER_R + 12) : 6.0f;
                gfx_fill_rect((int)bx, (int)sy - 14, 26, 28, RGB(70, 75, 90));
                for (int c = 0; c < 4; c++) {
                    float cx = bx + 6.0f + (float)((c & 1) * 12);
                    float cy = sy - 7.0f + (float)((c >> 1) * 14) + sinf(G.race_t * 9.0f + (float)(k + c)) * 2.0f;
                    uint16_t col = crowd_cols[(h + c) % 6];
                    gfx_fill_circle(cx, cy, 4.5f, col);
                }
            } else {
                if ((h & 3) == 0) continue;
                float r = 15.0f + (float)((h >> 4) % 10);
                float x = side ? (LCD_W - 10.0f - (float)((h >> 8) % 18)) : (10.0f + (float)((h >> 8) % 18));
                float sy = sy_of(kd) + (float)((h >> 16) % 24);
                gfx_fill_circle(x, sy, r, C_TREE);
                gfx_fill_circle(x - r * 0.25f, sy - r * 0.25f, r * 0.6f, C_TREE_L);
            }
        }
    }
}

static void draw_kayak(const boat_t *b, const sprite_t *upright, const sprite_t *lean_l,
                       const sprite_t *lean_r, uint8_t alpha, bool boosted)
{
    const float sy = sy_of(b->d);
    const float hl = spr_kayak_player.h * 0.5f;
    if (sy + hl + 90 < gfx_clip_y0() || sy - hl - 35 > gfx_clip_y1()) {
        return;
    }
    const float cx = b->x;

    if (b->v > 0.4f && alpha == 255) {
        const float L = fminf(92.0f, b->v * 14.5f);
        uint16_t wcol = boosted ? C_GOLD : C_FOAM;
        gfx_line(cx - 9, sy + hl - 18, cx - 9 - L * 0.36f, sy + hl + L, boosted ? 4.5f : 3.0f, wcol);
        gfx_line(cx + 9, sy + hl - 18, cx + 9 + L * 0.36f, sy + hl + L, boosted ? 4.5f : 3.0f, wcol);
        gfx_line(cx - 3, sy - hl + 2, cx - 16, sy - hl + 28, 2.5f, wcol);
        gfx_line(cx + 3, sy - hl + 2, cx + 16, sy - hl + 28, 2.5f, wcol);
    }

    const sprite_t *frame = b->paddle < -0.35f ? lean_l : (b->paddle > 0.35f ? lean_r : upright);
    gfx_sprite_rot_alpha(frame, cx, sy, b->yaw, alpha);
    gfx_sprite_rot_alpha(&spr_paddle, cx, sy + PADDLE_DY, b->yaw + b->paddle * 0.55f, alpha);
}

static void draw_ghost_kayak(void)
{
    if (G.mode != MODE_SPRINT || G.save.ghost_len < 2) return;
    if (G.st != ST_RACE && G.st != ST_FINISH) return;

    float gd = storage_ghost_dist(&G.save, G.race_t);
    float sy = sy_of(gd);
    const float hl = spr_kayak_player.h * 0.5f;
    if (sy + hl < gfx_clip_y0() || sy - hl > gfx_clip_y1()) return;

    float gpad = sinf(G.race_t * 6.5f) * 0.65f;
    gfx_sprite_alpha(&spr_kayak_player, LANE_ME + 18.0f, sy, 96);
    gfx_sprite_rot_alpha(&spr_paddle, LANE_ME + 18.0f, sy + PADDLE_DY, gpad * 0.55f, 96);
}

static bool cpu_on_screen(float sy)
{
    return sy > -40.0f && sy < LCD_H + 40.0f;
}

static void draw_particles(void)
{
    for (int i = 0; i < NPART; i++) {
        const part_t *p = &s_part[i];
        if (p->life <= 0.0f) continue;
        if (p->screen_space) {
            if (p->d + 6 < gfx_clip_y0() || p->d - 6 > gfx_clip_y1()) continue;
            gfx_fill_rect((int)p->x, (int)p->d, 6, 6, p->col);
        } else {
            float sy = sy_of(p->d);
            if (sy + 12 < gfx_clip_y0() || sy - 12 > gfx_clip_y1()) continue;
            gfx_fill_circle(p->x, sy, 1.5f + p->life * 7.0f, p->col);
        }
    }
}

static void draw_speed_lines(void)
{
    if (G.st != ST_RACE) return;
    if (G.me.v < 5.2f && G.surge_t <= 0.0f) return;

    uint16_t col = G.surge_t > 0.0f ? C_GOLD : C_FOAM;
    int count = G.surge_t > 0.0f ? 8 : 4;
    for (int i = 0; i < count; i++) {
        float y = fmodf(G.race_t * 680.0f + (float)i * 63.0f, (float)LCD_H);
        if (y + 32 < gfx_clip_y0() || y > gfx_clip_y1()) continue;
        int x = (i & 1) ? (RIVER_R - 8 - (i * 5)) : (RIVER_L + 4 + (i * 5));
        gfx_fill_rect(x, (int)y, 2, 28, col);
    }
}

static void draw_meter(float rel, int next)
{
    const int y = 446, h = 18, xl = 90, cx = 240;
    const int tz = (int)(tilt_th() * 150.0f);
    gfx_fill_rect(xl - 4, y - 4, 308, h + 8, C_DARK);
    gfx_fill_rect(xl, y, 150 - tz, h, next <= 0 ? C_BL_ON : C_BL_OFF);
    gfx_fill_rect(cx + tz, y, 150 - tz, h, next >= 0 ? C_BR_ON : C_BR_OFF);
    gfx_text(xl - 26, y + 2, "L", 2, C_WHITE);
    gfx_text(xl + 300 + 14, y + 2, "R", 2, C_WHITE);
    int px = cx + (int)(clampf(rel, -1.0f, 1.0f) * 150.0f);
    gfx_fill_rect(px - 4, y - 8, 8, h + 16, C_WHITE);
}

static void draw_rhythm(void)
{
    const int x = 90, w = 300, y = 428, h = 7;
    const float r = (G.race_t - G.me.last_t) / ideal_interval(speed_frac(G.me.v));
    gfx_fill_rect(x, y, w, h, C_DARK);
    const int g0 = x + (int)(0.70f / 2.0f * w), g1 = x + (int)(1.35f / 2.0f * w);
    gfx_fill_rect(g0, y, g1 - g0, h, RGB(40, 110, 60));
    const int fx = x + (int)(clampf(r / 2.0f, 0.0f, 1.0f) * w);
    gfx_fill_rect(x, y + 2, fx - x, h - 4, (r >= 0.70f && r <= 1.35f) ? C_GREEN : C_LBLUE);
}

static const sprite_t *rival_dot_sprite(void)
{
    if (G.mode == MODE_2P) return &spr_dot_cpu;
    switch (G.rival) {
    case RIVAL_SPRINTER: return &spr_dot_sprinter;
    case RIVAL_CLOSER:   return &spr_dot_closer;
    default:             return &spr_dot_cpu;
    }
}

static void draw_hud(void)
{
    char buf[40];
    float rel = G.tilt - G.center;

    /* Top progress bar (not shown in Endless; Endless shows distance + wave gap) */
    if (G.mode != MODE_ENDLESS) {
        gfx_fill_rect(70, 14, 340, 12, C_DARK);
        for (int i = 0; i < 2; i++) {
            for (int j = 0; j < 2; j++) {
                gfx_fill_rect(412 + i * 6, 14 + j * 6, 6, 6, ((i + j) & 1) ? C_BLACK : C_WHITE);
            }
        }
        /* Ghost PB dot */
        if (G.mode == MODE_SPRINT && G.save.ghost_len >= 2 && (G.st == ST_RACE || G.st == ST_FINISH)) {
            float gd = storage_ghost_dist(&G.save, G.race_t);
            gfx_fill_circle_alpha(70.0f + 340.0f * clampf(gd / RACE_LEN, 0.0f, 1.0f), 20.0f, 6.0f, C_CYAN, 150);
        }
        /* Rival dot (art/cpu_dot.png!) */
        if (G.mode == MODE_SPRINT || G.mode == MODE_2P) {
            gfx_sprite(rival_dot_sprite(), 70.0f + 340.0f * clampf(G.cpu.d / RACE_LEN, 0.0f, 1.0f), 20.0f);
        }
        /* Player gold dot */
        gfx_sprite(&spr_dot_me, 70.0f + 340.0f * clampf(G.me.d / RACE_LEN, 0.0f, 1.0f), 20.0f);
    } else if (G.st == ST_RACE || G.st == ST_FINISH) {
        snprintf(buf, sizeof(buf), "%.0fM", G.me.d);
        gfx_text_c(240, 12, buf, 3, C_GOLD);
    }

    if (G.st == ST_RACE || G.st == ST_FINISH) {
        float t = G.me.fin >= 0.0f ? G.me.fin : G.race_t;
        snprintf(buf, sizeof(buf), "%.1f", t);
        gfx_text(18, 38, buf, 3, C_WHITE);

        if (G.mode == MODE_2P) {
            gfx_text(LCD_W - 18 - gfx_text_width("2P VS", 3), 38, "2P VS", 3, C_CYAN);
        } else if (G.mode == MODE_ENDLESS) {
            snprintf(buf, sizeof(buf), "WAVE -%.0fM", fmaxf(0.0f, G.me.d - G.wave_d));
            gfx_text(LCD_W - 18 - gfx_text_width(buf, 2), 42, buf, 2,
                     (G.me.d - G.wave_d) < 8.0f ? C_RED : C_CYAN);
        } else {
            snprintf(buf, sizeof(buf), "LV %d", G.level);
            gfx_text(LCD_W - 18 - gfx_text_width(buf, 3), 38, buf, 3, C_YELLOW);
        }

        snprintf(buf, sizeof(buf), "%.1f M/S", G.me.v);
        gfx_text(18, 404, buf, 2, G.surge_t > 0.0f ? C_GOLD : C_WHITE);

        /* Surge meter (bottom right above tilt bar) */
        const int sx = 310, sy = 406, sw = 152, sh = 10;
        gfx_fill_rect(sx - 2, sy - 2, sw + 4, sh + 4, C_DARK);
        if (G.surge_t > 0.0f) {
            int fw = (int)(sw * (G.surge_t / SURGE_DUR));
            gfx_fill_rect(sx, sy, fw, sh, C_GOLD);
            gfx_text(sx + 18, sy - 16, "SURGE!", 2, C_GOLD);
        } else {
            int fw = (sw * G.surge_charge) / SURGE_NEED;
            bool ready = (G.surge_charge >= SURGE_NEED);
            uint16_t scol = ready ? ((((int)(G.race_t * 8.0f)) & 1) ? C_GOLD : C_WHITE) : C_CYAN;
            gfx_fill_rect(sx, sy, fw, sh, scol);
            if (ready) {
                gfx_text(sx - 12, sy - 16, "SURGE READY!", 2, C_GOLD);
            }
        }

        /* Off-screen rival arrow */
        if (G.mode == MODE_SPRINT || G.mode == MODE_2P) {
            float csy = sy_of(G.cpu.d);
            float gap = G.cpu.d - G.me.d;
            uint16_t rcol = rival_color(G.rival);
            if (!cpu_on_screen(csy)) {
                if (csy <= -40.0f) {
                    gfx_sprite(&spr_cpu_arrow, LANE_CPU, 84);
                    snprintf(buf, sizeof(buf), "+%.0fM", gap);
                    gfx_text_c(LANE_CPU, 104, buf, 2, rcol);
                } else {
                    gfx_sprite_rot(&spr_cpu_arrow, LANE_CPU, 378, 3.14159265f);
                    snprintf(buf, sizeof(buf), "%.0fM", gap);
                    gfx_text_c(LANE_CPU, 346, buf, 2, rcol);
                }
            }
        }

        if (G.st == ST_RACE) {
            if (G.msg && G.msg_t > 0.0f) {
                gfx_text_c(240, 96, G.msg, 4, G.msg_col);
            }
            if (G.combo >= 3) {
                snprintf(buf, sizeof(buf), "COMBO X%d", G.combo);
                gfx_text_c(240, 134, buf, 2, G.combo >= 5 ? C_GOLD : C_YELLOW);
            }
            if (G.zone_msg && G.zone_msg_t > 0.0f) {
                gfx_text_c(240, 162, G.zone_msg, 3, G.zone_msg_col);
            } else if (G.deep_t > 0.0f && (((int)(G.deep_t * 6.0f)) & 1) == 0) {
                gfx_text_c(240, 166, "TILT DEEPER!", 3, C_ORANGE);
            }
            if (G.t >= 0.9f && G.race_t < 8.5f && G.me.v < 1.5f) {
                gfx_text_c(240, 202, "LONG SLOW PULLS", 2, C_WHITE);
            }
            draw_rhythm();
            draw_meter(rel, -G.me.side);
        }
    } else {
        draw_meter(rel, G.st == ST_TITLE ? -G.menu_side : 0);
    }
}

static void draw_button(int x, int y, int w, int h, const char *label, bool on, uint16_t accent)
{
    gfx_fill_rect(x, y, w, h, on ? accent : C_DARK);
    gfx_fill_rect(x, y, w, 2, accent);
    gfx_fill_rect(x, y + h - 2, w, 2, accent);
    gfx_fill_rect(x, y, 2, h, accent);
    gfx_fill_rect(x + w - 2, y, 2, h, accent);
    gfx_text_c(x + w / 2, y + (h - 14) / 2, label, 2, on ? C_BLACK : C_WHITE);
}

static void draw_touch_marker(void)
{
    if (G.touching) {
        gfx_ring_alpha((float)G.tx, (float)G.ty, 20.0f, 3.0f, C_WHITE, 210);
    }
}

static void draw_settings(void)
{
    static const char *mode_short[MODE_COUNT] = {"SPRINT", "SLALOM", "ENDLESS", "2P VS"};
    char buf[48];
    gfx_fill_rect_alpha(36, 24, 408, 432, C_PANEL, 240);
    gfx_fill_rect(36, 24, 408, 4, C_CYAN);
    gfx_text_c(240, 40, "SETTINGS", 4, C_CYAN);

    gfx_text(56, 76, "MODE", 2, C_GREY);
    for (int m = 0; m < MODE_COUNT; m++) {
        const int b = B_SPRINT + m;
        draw_button(s_btn[b].x, s_btn[b].y, s_btn[b].w, s_btn[b].h, mode_short[m], G.mode == (mode_t)m, C_CYAN);
    }

    const bool lv_used = (G.mode == MODE_SPRINT || G.mode == MODE_SLALOM);
    gfx_text(56, 220, "LEVEL", 2, lv_used ? C_GREY : C_DARK);
    draw_button(s_btn[B_LVL_DN].x, s_btn[B_LVL_DN].y, s_btn[B_LVL_DN].w, s_btn[B_LVL_DN].h, "-", false,
                G.level > 1 ? C_GOLD : C_GREY);
    draw_button(s_btn[B_LVL_UP].x, s_btn[B_LVL_UP].y, s_btn[B_LVL_UP].w, s_btn[B_LVL_UP].h, "+", false,
                G.level < MAX_LEVEL ? C_GOLD : C_GREY);
    snprintf(buf, sizeof(buf), "LV %d", G.level);
    gfx_text_c(240, 242, buf, 3, lv_used ? C_GOLD : C_GREY);
    if (G.mode == MODE_SPRINT) {
        static const int lv_secs[MAX_LEVEL] = {70, 64, 59, 55, 50, 47, 44, 42, 39, 37};
        snprintf(buf, sizeof(buf), "%s ~%dS", rival_name(rival_for_level(G.level)), lv_secs[G.level - 1]);
        gfx_text_c(240, 272, buf, 2, rival_color(rival_for_level(G.level)));
    }

    gfx_text(56, 300, "FEEL", 2, C_GREY);
    draw_button(s_btn[B_BUZZ].x, s_btn[B_BUZZ].y, s_btn[B_BUZZ].w, s_btn[B_BUZZ].h,
                board_haptics_enabled() ? "BUZZ ON" : "BUZZ OFF", board_haptics_enabled(), C_GREEN);
    draw_button(s_btn[B_SOUND].x, s_btn[B_SOUND].y, s_btn[B_SOUND].w, s_btn[B_SOUND].h,
                audio_enabled() ? "SOUND ON" : "SOUND OFF", audio_enabled(), C_GREEN);

    if (G.save.best_sprint_ms > 0) {
        snprintf(buf, sizeof(buf), "SPRINT PB %.1fS", G.save.best_sprint_ms / 1000.0f);
        gfx_text_c(240, 374, buf, 2, C_GOLD);
    }
    draw_button(s_btn[B_DONE].x, s_btn[B_DONE].y, s_btn[B_DONE].w, s_btn[B_DONE].h, "DONE", true, C_YELLOW);
    draw_touch_marker();
}

static void draw_overlay(void)
{
    char buf[48];
    switch (G.st) {
    case ST_SETTINGS:
        draw_settings();
        break;

    case ST_TITLE: {
        gfx_fill_rect_alpha(40, 44, 400, 358, C_PANEL, 232);
        gfx_fill_rect(40, 44, 400, 4, C_YELLOW);
        gfx_text_c(240, 62, "KAYAK RACE", 5, C_YELLOW);

        /* Mode pill: tap to open settings */
        gfx_fill_rect(T_MODE_X, T_MODE_Y, T_MODE_W, T_MODE_H, C_DARK);
        gfx_fill_rect(T_MODE_X, T_MODE_Y, T_MODE_W, 2, C_CYAN);
        gfx_text_c(240, T_MODE_Y + 10, s_mode_names[G.mode], 2, C_CYAN);
        gfx_text_c(240, T_MODE_Y + 30, "TAP TO CHANGE", 1, C_GREY);

        /* Mode-specific record / info line */
        if (G.mode == MODE_SPRINT) {
            if (G.save.best_sprint_ms > 0) {
                snprintf(buf, sizeof(buf), "LV %d  PB %.1fS  GHOST ON",
                         G.level, G.save.best_sprint_ms / 1000.0f);
            } else {
                snprintf(buf, sizeof(buf), "LV %d  VS %s", G.level, rival_name(rival_for_level(G.level)));
            }
            gfx_text_c(240, 194, buf, 2, C_GOLD);
        } else if (G.mode == MODE_SLALOM) {
            if (G.save.best_slalom_ms > 0) {
                snprintf(buf, sizeof(buf), "PB %.1fS  2X TILT=STEER", G.save.best_slalom_ms / 1000.0f);
            } else {
                snprintf(buf, sizeof(buf), "GATES + LOGS + CHUTES");
            }
            gfx_text_c(240, 194, buf, 2, C_GREEN);
        } else if (G.mode == MODE_ENDLESS) {
            snprintf(buf, sizeof(buf), "BEST: %luM  OUTRUN WAVE!", (unsigned long)G.save.best_endless_m);
            gfx_text_c(240, 194, buf, 2, C_LBLUE);
        } else {
            gfx_text_c(240, 194, "ESP-NOW HEAD TO HEAD", 2, C_CLOSER);
        }

        gfx_text_c(240, 226, "TILT L+R IN RHYTHM", 2, C_LBLUE);
        gfx_text_c(240, 248, "6 PERFECTS -> PITCH SURGE", 2, C_LBLUE);

        if ((((int)(G.t * 2.5f)) & 1) == 0) {
            gfx_text_c(240, 282, "ROW TO START", 3, C_GREEN);
        }
        if (!G.imu_ok) {
            gfx_text_c(240, 308, "NO IMU - AI/BOOT PADDLE", 2, C_RED);
        }
        draw_button(T_SET_X, T_SET_Y, T_SET_W, T_SET_H, "SETTINGS", false, C_CYAN);
        draw_touch_marker();
        break;
    }

    case ST_LOBBY: {
        gfx_fill_rect_alpha(40, 74, 400, 284, C_PANEL, 236);
        gfx_fill_rect(40, 74, 400, 4, C_CLOSER);
        gfx_text_c(240, 96, "2P ESP-NOW", 4, C_CYAN);

        if (!G.peer.connected) {
            int dots = ((int)(G.t * 3.0f)) % 4;
            snprintf(buf, sizeof(buf), "SEARCHING%.*s", dots, "...");
            gfx_text_c(240, 168, buf, 3, C_YELLOW);
            gfx_text_c(240, 214, "OPEN 2P ON SECOND BOARD", 2, C_LBLUE);
        } else {
            snprintf(buf, sizeof(buf), "RIVAL FOUND! (%d DBM)", G.peer.rssi);
            gfx_text_c(240, 152, buf, 2, C_GREEN);
            gfx_text_c(240, 190, G.lobby_ready ? "YOU: READY!" : "ROW TO READY UP", 3,
                       G.lobby_ready ? C_GREEN : C_YELLOW);
            gfx_text_c(240, 236, G.peer.peer_ready ? "RIVAL: READY!" : "RIVAL: WAITING...", 2,
                       G.peer.peer_ready ? C_GREEN : C_LBLUE);
        }
        draw_button(T_MENU_X, T_MENU_Y, T_MENU_W, T_MENU_H, "MENU", false, C_GREY);
        draw_touch_marker();
        break;
    }

    case ST_COUNT: {
        snprintf(buf, sizeof(buf), "%d", countdown_number(G.t));
        gfx_text_c(240, 118, buf, 20, C_WHITE);
        if (G.false_start) {
            gfx_text_c(240, 290, "FALSE START!", 3, C_RED);
        } else {
            gfx_text_c(240, 290, "HOLD STEADY", 3, C_YELLOW);
            if (G.mode == MODE_SPRINT) {
                snprintf(buf, sizeof(buf), "VS %s (LV %d)", rival_name(G.rival), G.level);
                gfx_text_c(240, 330, buf, 2, rival_color(G.rival));
            }
        }
        break;
    }

    case ST_RACE:
        if (G.t < 0.9f) {
            gfx_text_c(240, 130, "ROW!", 12, C_GREEN);
        }
        break;

    case ST_FINISH: {
        if (G.me.fin < 0.0f) {
            /* CPU took it: you still have to cross the line for your time to count. */
            gfx_text_c(240, 120, "CPU WINS", 4, C_RED);
            gfx_text_c(240, 160, "KEEP ROWING!", 3, C_YELLOW);
            break;
        }
        if (G.t < 0.55f) break;
        gfx_fill_rect_alpha(34, 62, 412, 334, C_PANEL, 236);
        uint16_t top_col = (G.mode == MODE_ENDLESS) ? C_CYAN : (G.winner == 1 ? C_GREEN : C_RED);
        gfx_fill_rect(34, 62, 412, 4, top_col);

        const char *title = (G.mode == MODE_ENDLESS)
                            ? "WAVE CAUGHT!"
                            : (G.winner == 1 ? "YOU WIN!" : (G.mode == MODE_2P ? "RIVAL WINS" : "CPU WINS"));
        gfx_text_c(240, 82, title, 5, top_col);

        if (G.new_record) {
            gfx_text_c(240, 126, "NEW RECORD!", 3, C_GOLD);
        }

        if (G.mode == MODE_ENDLESS) {
            snprintf(buf, sizeof(buf), "DIST %.0f M  BEST %lu M", G.me.d, (unsigned long)G.save.best_endless_m);
            gfx_text_c(240, 160, buf, 2, C_WHITE);
        } else {
            if (G.me.fin >= 0.0f) {
                snprintf(buf, sizeof(buf), "TIME %.2f S", G.me.fin);
            } else {
                snprintf(buf, sizeof(buf), "TIME --");
            }
            gfx_text_c(240, 158, buf, 3, C_WHITE);

            if ((G.mode == MODE_SPRINT || G.mode == MODE_2P) && G.me.fin >= 0.0f && G.cpu.fin >= 0.0f) {
                snprintf(buf, sizeof(buf), "GAP %.2f S", fabsf(G.me.fin - G.cpu.fin));
                gfx_text_c(240, 192, buf, 2, C_LBLUE);
            }
        }

        /* Post-race performance breakdown */
        int pct = G.strokes_total > 0 ? (G.strokes_perfect * 100) / G.strokes_total : 0;
        snprintf(buf, sizeof(buf), "MAX %.1f M/S   PERF %d%%", G.max_speed, pct);
        gfx_text_c(240, 224, buf, 2, C_LBLUE);
        snprintf(buf, sizeof(buf), "BEST COMBO X%d", G.best_combo);
        gfx_text_c(240, 252, buf, 2, C_YELLOW);

        if (G.mode == MODE_SPRINT || G.mode == MODE_SLALOM) {
            if (G.winner == 1 && G.level >= MAX_LEVEL) {
                snprintf(buf, sizeof(buf), "TOP LEVEL BEATEN!");
            } else {
                snprintf(buf, sizeof(buf), G.winner == 1 ? "NEXT: LEVEL %d" : "RETRY LEVEL %d",
                         G.winner == 1 ? G.level + 1 : G.level);
            }
            gfx_text_c(240, 286, buf, 2, C_GOLD);
        }

        if (G.race_t - G.me.fin > 1.2f && ((((int)(G.t * 2.5f)) & 1) == 0)) {
            gfx_text_c(240, 330, "TAP TO CONTINUE", 2, C_GREEN);
        }
        break;
    }
    }
}

static void draw_rival_kayak(void)
{
    if (G.mode != MODE_SPRINT && G.mode != MODE_2P) return;
    if (G.mode == MODE_2P || G.rival == RIVAL_METRONOME) {
        draw_kayak(&G.cpu, &spr_kayak_cpu, &spr_kayak_cpu_0, &spr_kayak_cpu_1, 255, false);
    } else if (G.rival == RIVAL_SPRINTER) {
        draw_kayak(&G.cpu, &spr_kayak_sprinter, &spr_kayak_sprinter_0, &spr_kayak_sprinter_1, 255, false);
    } else {
        draw_kayak(&G.cpu, &spr_kayak_closer, &spr_kayak_closer_0, &spr_kayak_closer_1, 255, false);
    }
}

static void render(void)
{
    draw_world();
    draw_rings();
    draw_ghost_kayak();
    draw_rival_kayak();
    draw_kayak(&G.me, &spr_kayak_player, &spr_kayak_player_0, &spr_kayak_player_1, 255,
               G.surge_t > 0.0f || G.combo >= 5);
    draw_particles();
    draw_trees_and_crowd();
    draw_speed_lines();
    draw_hud();
    draw_overlay();
}

/* ---------- Stickman Decathlon event 10: Kayak Sprint 200 m ---------- */

void kayak_init(void)
{
    memset(&G, 0, sizeof(G));
    storage_init(&G.save);

    G.level = G.save.best_level;
    if (G.level < 1) G.level = 1;
    if (G.level > MAX_LEVEL) G.level = MAX_LEVEL;
    board_haptics_enable(G.save.haptics_on);
    audio_enable(G.save.audio_on);

    G.mode = MODE_SPRINT;
    G.imu_ok = board_imu_ok();
    reset_race();
    G.st = ST_TITLE;
}

int kayak_get_level(void)
{
    return G.level;
}

void kayak_set_level(int lv)
{
    G.level = lv < 1 ? 1 : (lv > MAX_LEVEL ? MAX_LEVEL : lv);
}

/* Buzz / sound preferences live in the kayak save (from before the decathlon). */
void kayak_save_prefs(void)
{
    G.save.haptics_on = board_haptics_enabled();
    G.save.audio_on = audio_enabled();
    storage_save(&G.save);
}

static void kayak_start(void)
{
    G.mode = MODE_SPRINT;
    G.done = false;
    read_imu(1.0f);
    G.center = G.tilt;
    G.pitch_center = G.pitch;
    start_countdown();
}

static bool kayak_update(float dt, const ev_input_t *in)
{
    G.tap = in->tap;
    G.tx = in->tx;
    G.ty = in->ty;
    update(dt);
    if (G.done) {
        audio_set_water_level(0.0f);
    }
    return G.done;
}

static float kayak_result(void)
{
    return G.me.fin;
}

static int kayak_place(void)
{
    return G.winner == 1 ? 1 : 2;
}

const event_def_t ev_kayak = {
    .name = "KAYAK 200 M",
    .how = {"TILT LEFT + RIGHT", "IN RHYTHM TO PADDLE", "LEAN IN DEEPER", "AS THE RACE GOES ON"},
    .lower_better = true,
    .unit = "S",
    .pts_zero = 90.0f,
    .pts_ref = 34.0f,
    .start = kayak_start,
    .update = kayak_update,
    .render = render,
    .result = kayak_result,
    .place = kayak_place,
};
