#pragma once

/* Countries for player profiles: flag (drawn in code) + chiptune anthem. */

#include <stdbool.h>
#include <stdint.h>
#include "anthems.h"

#define COUNTRY_NONE 255

typedef struct {
    const char *code;   /* ISO 3166 alpha-2, matches the anthem file */
    const char *ioc;    /* three-letter sports code shown in tight spots */
    const char *name;   /* display name, <= 11 chars */
    uint16_t main;      /* jersey colour */
    uint16_t second;    /* trim colour */
} country_t;

extern const country_t g_countries[];
extern const int g_country_count;

/** Draw country `c`'s flag with its top-left at (x, y), size w x h.
 *  `wave` = ripple amplitude in px (0 = flat), `phase` animates it. */
void flag_draw(int c, float x, float y, float w, float h, float wave, float phase);
/** Mirror image (the back of the cloth): pole on the right, streaming left. For a flag carried rightwards. */
void flag_draw_flip(int c, float x, float y, float w, float h, float wave, float phase);

/** The country's anthem, or NULL. */
const anthem_t *country_anthem(int c);

/** Play / stop the country's anthem (chiptune). */
void country_anthem_play(int c, float gain);
