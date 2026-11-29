#pragma once

/* Player profiles: up to 8 athletes, each with an 8-character name and a
 * country. One is active; records are signed with it. Saved in NVS. */

#include <stdbool.h>
#include <stdint.h>

#define PLAYER_MAX      8
#define PLAYER_NAME_LEN 8

typedef struct {
    char name[PLAYER_NAME_LEN + 1];   /* "" = empty slot */
    uint8_t country;                  /* index into g_countries, COUNTRY_NONE if unset */
} player_t;

void players_init(void);
/** Slot i (may be empty). */
const player_t *player_get(int i);
/** Active player, or NULL if nobody has signed up. */
const player_t *player_active(void);
int player_active_index(void);
void player_set_active(int i);
/** Store a profile in slot i and make it active. */
void player_save(int i, const char *name, uint8_t country);
void player_delete(int i);
/** First empty slot, or -1. */
int player_free_slot(void);
