/*
 * Kayak Sprint 200 m: Stickman Decathlon event 10.
 *
 * Tilt left / right in rhythm to paddle (gyro snap adds a little power), lean
 * deeper as the race goes on, pitch forward when SURGE READY for a Hydro Surge.
 * One CPU rival from a 10-level ladder (three pacing styles) plus your PB ghost.
 * (The old slalom / endless / 2-player modes were removed.)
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
#include "sprites.h"   /* generated from the PNGs in art/ at build time */
#include "event.h"
#include "rewind.h"
#include "ghost.h"

static bool s_ai_ok = true;   /* the AI button paddles / surges (not in single events: it pauses) */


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

typedef enum { ST_COUNT, ST_RACE, ST_FINISH } state_t;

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

#define NPART 96
#define NRING 24

static part_t s_part[NPART];
static ring_t s_ring[NRING];

static const float s_combo_notes[10] = {
    523.25f, 587.33f, 659.25f, 783.99f, 880.00f,
    1046.5f, 1174.7f, 1318.5f, 1568.0f, 1760.0f
};

static struct {
    state_t st;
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

    int menu_side, menu_strokes;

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

    /* Level & rival */
    int level, winner;
    rival_t rival;
    float cpu_next;
    int cpu_side;
    float rapids_haptic_t;

    /* Ghost recording */
    uint16_t rec_dm[GHOST_MAX_SAMPLES];
    int rec_len;
    float rec_next_t;

    /* Touch (fed by the app) */
    bool touching, touch_was, tap;
    int tx, ty;
    bool done;          /* event finished: hand the result back to the app */

    int fps;
} G;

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
    float p = clampf(G.me.d / RACE_LEN, 0.0f, 1.0f);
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
    init_boat(&G.me, LANE_ME);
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
    G.rapids_haptic_t = 0.0f;
    G.rec_len = 0;
    G.rec_next_t = 0.0f;

    memset(s_part, 0, sizeof(s_part));
    memset(s_ring, 0, sizeof(s_ring));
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

static void player_stroke(int side)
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

/* Returns -1/1 for a new stroke, 0 otherwise. */
static int detect_stroke(float rel, int last_side, bool btn_ai, bool btn_boot)
{
    /* Without IMU, AI = right paddle, BOOT = left paddle (or alternate if only one is tapped). */
    if (!G.imu_ok) {
        if (btn_ai && btn_boot) return last_side == -1 ? 1 : -1;
        if (btn_ai) return 1;
        if (btn_boot) return -1;
    }

    const float th = tilt_th();
    if (rel < -th && last_side != -1) {
        return -1;
    }
    if (rel > th && last_side != 1) {
        return 1;
    }

    return 0;
}

static void save_finish_records(void)
{
    bool dirty = false;
    if (G.me.fin >= 0.0f) {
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
    bool btn_ai = board_btn_ai_pressed() && s_ai_ok;   /* single events: AI = pause */
    bool btn_boot = board_btn_boot_pressed();

    /* Touch is read by the app (app.c) and handed in through ev_kayak.update(). */

    switch (G.st) {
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

        int s = detect_stroke(rel, G.me.side, btn_ai, btn_boot);
        if (s) {
            player_stroke(s);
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
        physics(&G.me, dt, true);
        if (ghost_active()) {
            /* the rival boat is the ghost: exactly the recorded run, paddling along */
            const float nd = ghost_dist(ghost_active(), G.race_t);
            G.cpu.v = dt > 0.0f ? (nd - G.cpu.d) / dt : 0.0f;
            G.cpu.d = nd;
            G.cpu.paddle = sinf(G.race_t * 6.5f) * 0.8f;
        } else {
            cpu_update(dt);
            physics(&G.cpu, dt, false);
        }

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

        if (G.st == ST_RACE && G.me.fin < 0.0f) {
            ghost_rec(G.race_t, G.me.d);
        }
        /* (old kayak-only PB trace, kept for the save format) */
        if (G.st == ST_RACE && G.race_t >= G.rec_next_t && G.rec_len < GHOST_MAX_SAMPLES) {
            G.rec_dm[G.rec_len++] = (uint16_t)clampf(G.me.d * 10.0f, 0.0f, 65000.0f);
            G.rec_next_t += GHOST_DT;
        }

        int stage = (int)(clampf(G.me.d / RACE_LEN, 0.0f, 0.999f) * TILT_STAGES);
        if (G.st == ST_RACE && stage > G.th_stage) {
            G.th_stage = stage;
            G.deep_t = 1.6f;
            board_vibrate(85);
        }

        /* Finish */
        {
            if (G.me.fin < 0.0f && G.me.d + BOW >= RACE_LEN) {
                G.me.fin = G.race_t;
                rewind_mark_finish();
                if (!G.winner) G.winner = 1;
            }
            if (G.cpu.fin < 0.0f && G.cpu.d + BOW >= RACE_LEN) {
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

    /* Lane buoys */
    for (int k = (int)floorf(dmin / 4.0f); k <= (int)ceilf(dmax / 4.0f); k++) {
        if (k < 0 || k * 4.0f > RACE_LEN) continue;
        gfx_fill_circle(BUOY_X + shake_x, sy_of(k * 4.0f), 5, (k & 1) ? C_RED : C_WHITE);
    }

    /* Distance markers every 50 m */
    int m_start = 50;
    int m_end = (int)RACE_LEN - 1;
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

    /* Finish line */
    {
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
        bool stadium = (kd >= 150.0f && kd <= RACE_LEN + 10.0f);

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

    /* Top progress bar */
    {
        gfx_fill_rect(70, 14, 340, 12, C_DARK);
        for (int i = 0; i < 2; i++) {
            for (int j = 0; j < 2; j++) {
                gfx_fill_rect(412 + i * 6, 14 + j * 6, 6, 6, ((i + j) & 1) ? C_BLACK : C_WHITE);
            }
        }
        /* Rival dot (art/cpu_dot.png!) */
        {
            if (ghost_active()) {
                gfx_fill_circle_alpha(70.0f + 340.0f * clampf(G.cpu.d / RACE_LEN, 0.0f, 1.0f), 20.0f, 7.0f, GHOST_COL, 200);
            } else {
                gfx_sprite(rival_dot_sprite(), 70.0f + 340.0f * clampf(G.cpu.d / RACE_LEN, 0.0f, 1.0f), 20.0f);
            }
        }
        /* Player gold dot */
        gfx_sprite(&spr_dot_me, 70.0f + 340.0f * clampf(G.me.d / RACE_LEN, 0.0f, 1.0f), 20.0f);
    }

    if (G.st == ST_RACE || G.st == ST_FINISH) {
        float t = G.me.fin >= 0.0f ? G.me.fin : G.race_t;
        snprintf(buf, sizeof(buf), "%.1f", t);
        gfx_text(18, 38, buf, 3, C_WHITE);

        if (ghost_active()) {
            snprintf(buf, sizeof(buf), "%s", ghost_label());
            gfx_text(LCD_W - 18 - gfx_text_width(buf, 2), 42, buf, 2, GHOST_COL);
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
        {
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
        draw_meter(rel, 0);
    }
}

static void draw_overlay(void)
{
    char buf[48];
    switch (G.st) {
    case ST_COUNT: {
        snprintf(buf, sizeof(buf), "%d", countdown_number(G.t));
        gfx_text_c(240, 118, buf, 20, C_WHITE);
        if (G.false_start) {
            gfx_text_c(240, 290, "FALSE START!", 3, C_RED);
        } else {
            gfx_text_c(240, 290, "HOLD STEADY", 3, C_YELLOW);
            if (ghost_active()) {
                snprintf(buf, sizeof(buf), "VS GHOST: %s", ghost_label());
                gfx_text_c(240, 330, buf, 2, GHOST_COL);
            } else {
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
        uint16_t top_col = G.winner == 1 ? C_GREEN : C_RED;
        gfx_fill_rect(34, 62, 412, 4, top_col);

        const char *title = G.winner == 1 ? "YOU WIN!" : "CPU WINS";
        gfx_text_c(240, 82, title, 5, top_col);

        if (G.new_record) {
            gfx_text_c(240, 126, "NEW RECORD!", 3, C_GOLD);
        }

        snprintf(buf, sizeof(buf), "TIME %.2f S", G.me.fin);
        gfx_text_c(240, 158, buf, 3, C_WHITE);
        if (G.cpu.fin >= 0.0f) {
            snprintf(buf, sizeof(buf), "GAP %.2f S", fabsf(G.me.fin - G.cpu.fin));
            gfx_text_c(240, 192, buf, 2, C_LBLUE);
        }

        /* Post-race performance breakdown */
        int pct = G.strokes_total > 0 ? (G.strokes_perfect * 100) / G.strokes_total : 0;
        snprintf(buf, sizeof(buf), "MAX %.1f M/S   PERF %d%%", G.max_speed, pct);
        gfx_text_c(240, 224, buf, 2, C_LBLUE);
        snprintf(buf, sizeof(buf), "BEST COMBO X%d", G.best_combo);
        gfx_text_c(240, 252, buf, 2, C_YELLOW);

        {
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
    if (ghost_active()) {
        /* see-through copy of a real run, with its name */
        draw_kayak(&G.cpu, &spr_kayak_player, &spr_kayak_player_0, &spr_kayak_player_1, 110, false);
        const float sy = sy_of(G.cpu.d);
        if (sy > 20.0f && sy < LCD_H - 20.0f) {
            gfx_text_c((int)G.cpu.x, (int)sy - 58, ghost_label(), 2, GHOST_COL);
        }
        return;
    }
    if (G.rival == RIVAL_METRONOME) {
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

    G.imu_ok = board_imu_ok();
    reset_race();
    G.st = ST_COUNT;
}

void kayak_set_ai_button(bool on)
{
    s_ai_ok = on;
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

static float kayak_gap(void)
{
    return (G.me.fin >= 0.0f && G.cpu.fin >= 0.0f) ? fabsf(G.me.fin - G.cpu.fin) : -1.0f;
}

static int kayak_place(void)
{
    return G.winner == 1 ? 1 : 2;
}

/* replays: G plus the particle / ring pools; the save data is never rolled back */
#define KAYAK_SNAP (sizeof(G) + sizeof(s_part) + sizeof(s_ring))
static void kayak_snapshot(void *dst)
{
    uint8_t *p = dst;
    memcpy(p, &G, sizeof(G));
    memcpy(p + sizeof(G), s_part, sizeof(s_part));
    memcpy(p + sizeof(G) + sizeof(s_part), s_ring, sizeof(s_ring));
}

static void kayak_restore(const void *src)
{
    const uint8_t *p = src;
    const save_data_t keep = G.save;
    memcpy(&G, p, sizeof(G));
    G.save = keep;
    memcpy(s_part, p + sizeof(G), sizeof(s_part));
    memcpy(s_ring, p + sizeof(G) + sizeof(s_part), sizeof(s_ring));
}

static void kayak_recal(void)
{
    read_imu(1.0f);
    G.center = G.tilt;
    G.pitch_center = G.pitch;
}

const event_def_t ev_kayak = {
    .recal = kayak_recal,
    .key = "kayak", .rules = 1,
    .state_size = KAYAK_SNAP, .replay_secs = 6.0f, .snapshot = kayak_snapshot, .restore = kayak_restore,
    .name = "KAYAK 200 M",
    .how = {"TILT LEFT + RIGHT", "IN RHYTHM TO PADDLE", "LEAN IN DEEPER", "AS THE RACE GOES ON"},
    .lower_better = true,
    .unit = "S",
    .pts_zero = 90.0f,
    .pts_ref = 32.0f,
    .start = kayak_start,
    .update = kayak_update,
    .render = render,
    .result = kayak_result,
    .place = kayak_place,
    .gap = kayak_gap,
};
