#pragma once

/*
 * Daily challenge, board side. The server names one event a day (UTC) and a
 * twist; the board learns it at a sync. Each athlete gets DAILY_TRIES tries at
 * it, the best counts and goes up with the next sync. A streak counts the days
 * in a row this board played the challenge. Saved in NVS ("daily").
 */

#include <stdbool.h>
#include <stdint.h>

#define DAILY_TRIES 3

typedef enum { TWIST_NONE, TWIST_TURBO, TWIST_MIRROR } twist_t;
#define TURBO_SPEED 1.2f   /* TURBO: the whole event runs this much faster */

void daily_init(void);
/** A sync brought the challenge for `day`: a new day clears the tries. */
void daily_set_day(uint32_t day);
uint32_t daily_day(void);
int daily_tries_left(int slot);
/** This athlete's best today, < 0 = none yet. */
float daily_best(int slot);
/** One try done (perf < 0 = foul, still uses the try). */
void daily_record(int slot, float perf, bool lower_better);
/** Days in a row with a try (0 once a day was missed). */
int daily_streak(void);
/** Sync upload: "Y <day> <ev> <rules> <tag> <cc> <perf>" for every athlete with a result today. */
int daily_upload_lines(char *buf, int room, const char *evkey, int rules);
