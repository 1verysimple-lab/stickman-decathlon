#pragma once

/*
 * Stickman Decathlon event plug-in interface. Each event is one module that
 * exports an event_def_t; app.c runs menus, scoring and records around it.
 */

#include <stdbool.h>

typedef enum {
    EV_100M, EV_CYCLE, EV_SHOTPUT, EV_SKATE, EV_SWIM,
    EV_DIVING, EV_DISCUS, EV_JAVELIN, EV_ARCHERY, EV_KAYAK,
    EV_COUNT
} event_id_t;

typedef struct {
    bool tap;          /* finger just touched the screen */
    int tx, ty;
    bool btn_ai, btn_boot;   /* button presses this frame */
} ev_input_t;

typedef struct {
    const char *name;        /* "100 M DASH" */
    const char *how[4];      /* up to four short how-to-play lines (NULL-terminated) */
    bool lower_better;       /* times: lower is better; distances/heights: higher */
    const char *unit;        /* "S" or "M" */
    float pts_zero;          /* performance worth 0 points */
    float pts_ref;           /* performance worth 1000 points */
    void (*start)(void);
    bool (*update)(float dt, const ev_input_t *in);   /* true once the event is over */
    void (*render)(void);                             /* called per screen strip */
    float (*result)(void);                            /* performance, < 0 = foul / DNF */
    int (*place)(void);                               /* races: 1 = won; NULL for other events */
} event_def_t;

/** Registry: NULL entries are events not built yet. */
extern const event_def_t *const g_events[EV_COUNT];

/** Decathlon points for a performance (0..~1200, own scoring table). */
int event_points(const event_def_t *ev, float perf);

/** "11.23 S" / "7.45 M" / "FOUL". */
void event_format(const event_def_t *ev, float perf, char *buf, int len);

extern const event_def_t ev_dash100;
extern const event_def_t ev_cycle;
extern const event_def_t ev_shotput;
extern const event_def_t ev_javelin;
extern const event_def_t ev_skate;
extern const event_def_t ev_swim;
extern const event_def_t ev_diving;
extern const event_def_t ev_discus;
extern const event_def_t ev_archery;
extern const event_def_t ev_kayak;
