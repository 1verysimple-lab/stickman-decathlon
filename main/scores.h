#pragma once

/* Highscores (top 5) per event and for full decathlon totals, saved in NVS. */

#include <stdbool.h>
#include <stdint.h>
#include "event.h"

#define SCORES_TOP 5
#define SCORE_NAME_LEN 9   /* 8 characters + terminator */

typedef struct {
    float perf;                    /* event performance (s or m); decathlon: total points */
    int32_t pts;
    char name[SCORE_NAME_LEN];
    uint8_t country;               /* g_countries index, 255 = none */
} score_entry_t;

typedef struct {
    uint8_t n;
    score_entry_t e[SCORES_TOP];
} score_table_t;

void scores_init(void);

/* decathlon totals ("deca"): bump when the points tables change. Old local totals
 * are cleared then, and the website starts a fresh decathlon board. */
#define DECA_RULES 2

/** Table for an event (EV_COUNT = decathlon totals). */
const score_table_t *scores_get(int ev);

/** Insert if it makes the top 5. Returns rank 0..4, or -1. Saved immediately. */
int scores_submit(int ev, float perf, int pts, const char *name, uint8_t country);

void scores_clear_all(void);
