#pragma once

/*
 * Trophy room: milestones per athlete, and the gear they unlock (shades,
 * cape, rainbow ribbon, gold headband, crown) that the athlete then wears.
 * Saved in NVS ("troph"), one record per athlete slot (tied to the name, so a
 * reused slot starts empty).
 */

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    /* one milestone per event */
    TR_100M, TR_CYCLE, TR_SHOT, TR_DISCUS, TR_SWIM, TR_DIVE, TR_HAMMER, TR_JAVELIN, TR_ARCHERY, TR_KAYAK,
    /* specials */
    TR_FIRST_GOLD,     /* win a race */
    TR_GHOST_BUSTER,   /* beat a ghost */
    TR_NATION_BEST,    /* beat your nation's record */
    TR_WORLD,          /* beat the world record */
    TR_FLIP_TURNER,    /* 3 perfect turns in one swim */
    TR_COMBO_KING,     /* a 3-trick combo in one dive */
    TR_DECATHLETE,     /* finish a decathlon */
    TR_CLUB_8000,
    TR_CLUB_9000,
    TR_ALL_ROUNDER,    /* a result in all ten events */
    TR_TURBO,          /* finish a TURBO daily */
    TR_STREAK_3,
    TR_STREAK_7,
    TR_PARTY,          /* win a hot-seat event */
    TR_CHAMPION,       /* win a knockout tournament */
    TR_COUNT
} trophy_id_t;

typedef enum { GEAR_SHADES, GEAR_CAPE, GEAR_RAINBOW, GEAR_GOLD_BAND, GEAR_CROWN, GEAR_NIGHT, GEAR_COUNT } gear_id_t;

typedef struct {
    const char *name;
    const char *how;       /* one short line */
    uint8_t tier;          /* 0 bronze, 1 silver, 2 gold */
} trophy_def_t;

typedef struct {
    const char *name;
    trophy_id_t unlock;    /* the trophy that unlocks it */
} gear_def_t;

extern const trophy_def_t g_trophies[TR_COUNT];
extern const gear_def_t g_gear[GEAR_COUNT];

void trophies_init(void);
bool trophy_has(int slot, trophy_id_t t);
int trophy_count(int slot);
/** Award it (once). Queues the popup. Returns true if it's new. */
bool trophy_award(int slot, trophy_id_t t);

bool gear_unlocked(int slot, gear_id_t g);
bool gear_on(int slot, gear_id_t g);
void gear_toggle(int slot, gear_id_t g);
/** Gear bits (1 << gear_id_t) the athlete is wearing (only unlocked ones). */
uint8_t gear_worn(int slot);

/* victory dances (DANCE_* in stickman.h): CLASSIC always, the rest unlock with trophies */
extern const char *const g_dance_names[];
bool dance_unlocked(int slot, int dance);
int dance_of(int slot);
/** Next unlocked dance for this athlete (wraps). */
void dance_next(int slot);
/** Every trophy as bits (1 << trophy_id_t), for the website. */
uint32_t trophy_bits(int slot);

/* things only the event knows, counted during one run */
typedef enum { NOTE_PERFECT_TURN, NOTE_DIVE_COMBO3, NOTE_COUNT } trophy_note_t;
void trophy_note(trophy_note_t n);
int trophy_notes(trophy_note_t n);
void trophy_notes_clear(void);

/* popup queue: newly earned trophies to show */
bool trophy_popup_peek(trophy_id_t *t, int *slot);
void trophy_popup_pop(void);
void trophy_popup_clear(void);
