/*
 * Trophy room: what's earned, what's worn. See trophies.h.
 */

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "nvs.h"
#include "players.h"
#include "trophies.h"
#include "stickman.h"

static const char *TAG = "trophies";

const trophy_def_t g_trophies[TR_COUNT] = {
    [TR_100M]         = {"SPEEDSTER",       "100 M UNDER 11.00 S", 0},
    [TR_CYCLE]        = {"TRACK STAR",      "CYCLING UNDER 66 S", 0},
    [TR_SHOT]         = {"IRON ARM",        "SHOT PUT OVER 22.5 M", 0},
    [TR_DISCUS]       = {"FRISBEE PRO",     "DISCUS OVER 68 M", 0},
    [TR_SWIM]         = {"TORPEDO",         "SWIM UNDER 48 S", 0},
    [TR_DIVE]         = {"HIGH FLYER",      "A 25 POINT DIVE", 0},
    [TR_HAMMER]       = {"THOR",            "HAMMER OVER 50 M", 0},
    [TR_JAVELIN]      = {"SPEAR MASTER",    "JAVELIN OVER 55 M", 0},
    [TR_ARCHERY]      = {"ROBIN HOOD",      "56 POINTS IN ARCHERY", 0},
    [TR_KAYAK]        = {"RIVER RAPID",     "KAYAK UNDER 36 S", 0},
    [TR_FIRST_GOLD]   = {"FIRST GOLD",      "WIN A RACE", 1},
    [TR_GHOST_BUSTER] = {"GHOST BUSTER",    "BEAT A GHOST", 1},
    [TR_NATION_BEST]  = {"NATIONAL HERO",   "BEAT YOUR NATION RECORD", 1},
    [TR_WORLD]        = {"TOP OF THE WORLD", "BEAT THE WORLD RECORD", 2},
    [TR_FLIP_TURNER]  = {"FLIP TURNER",     "3 PERFECT TURNS IN A SWIM", 1},
    [TR_COMBO_KING]   = {"COMBO KING",      "A 3-TRICK DIVE COMBO", 1},
    [TR_DECATHLETE]   = {"DECATHLETE",      "FINISH A DECATHLON", 0},
    [TR_CLUB_8000]    = {"8000 CLUB",       "8000 DECATHLON POINTS", 1},
    [TR_CLUB_9000]    = {"9000 CLUB",       "9000 DECATHLON POINTS", 2},
    [TR_ALL_ROUNDER]  = {"ALL-ROUNDER",     "A RESULT IN ALL 10 EVENTS", 1},
    [TR_TURBO]        = {"TURBO CHARGED",   "FINISH A TURBO DAILY", 0},
    [TR_STREAK_3]     = {"ON A ROLL",       "3-DAY DAILY STREAK", 1},
    [TR_STREAK_7]     = {"IRON WILL",       "7-DAY DAILY STREAK", 2},
    [TR_PARTY]        = {"PARTY ANIMAL",    "WIN A HOT-SEAT EVENT", 0},
    [TR_CHAMPION]     = {"CHAMPION",        "WIN A KNOCKOUT", 2},
};

const gear_def_t g_gear[GEAR_COUNT] = {
    [GEAR_SHADES]    = {"SHADES", TR_FIRST_GOLD},
    [GEAR_CAPE]      = {"CAPE", TR_GHOST_BUSTER},
    [GEAR_RAINBOW]   = {"RAINBOW RIBBON", TR_STREAK_3},
    [GEAR_GOLD_BAND] = {"GOLD HEADBAND", TR_CLUB_8000},
    [GEAR_CROWN]     = {"CROWN", TR_WORLD},
    [GEAR_NIGHT]     = {"NIGHT STADIUM", TR_DECATHLETE},
};

typedef struct {
    char owner[PLAYER_NAME_LEN + 1];
    uint32_t got;      /* 1 << trophy_id_t */
    uint8_t gear;      /* 1 << gear_id_t the athlete switched on */
    uint8_t dance;     /* DANCE_* (fits in what was padding: old saves read as 0 = CLASSIC) */
} rec_t;

static rec_t s_rec[PLAYER_MAX];
static int s_notes[NOTE_COUNT];
static struct { uint8_t t, slot; } s_pop[6];
static int s_npop;

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open("troph", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "r", s_rec, sizeof(s_rec));
        nvs_commit(h);
        nvs_close(h);
    }
}

void trophies_init(void)
{
    memset(s_rec, 0, sizeof(s_rec));
    nvs_handle_t h;
    if (nvs_open("troph", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_rec);
        if (nvs_get_blob(h, "r", s_rec, &len) != ESP_OK || len != sizeof(s_rec)) {
            memset(s_rec, 0, sizeof(s_rec));
        }
        nvs_close(h);
    }
}

/* the record for this slot, if it belongs to the athlete in it now */
static rec_t *mine(int slot, bool claim)
{
    if (slot < 0 || slot >= PLAYER_MAX) {
        return NULL;
    }
    const player_t *p = player_get(slot);
    if (!p || !p->name[0]) {
        return NULL;
    }
    rec_t *r = &s_rec[slot];
    if (strcmp(r->owner, p->name)) {
        if (!claim) {
            return NULL;
        }
        memset(r, 0, sizeof(*r));   /* a new athlete in a reused slot */
        snprintf(r->owner, sizeof(r->owner), "%s", p->name);
    }
    return r;
}

bool trophy_has(int slot, trophy_id_t t)
{
    const rec_t *r = mine(slot, false);
    return r && (r->got & (1u << t));
}

int trophy_count(int slot)
{
    const rec_t *r = mine(slot, false);
    return r ? __builtin_popcount(r->got) : 0;
}

bool trophy_award(int slot, trophy_id_t t)
{
    rec_t *r = mine(slot, true);
    if (!r || (r->got & (1u << t))) {
        return false;
    }
    r->got |= 1u << t;
    /* a reward that comes with it goes straight on */
    for (int g = 0; g < GEAR_COUNT; g++) {
        if (g_gear[g].unlock == t) {
            r->gear |= 1u << g;
        }
    }
    save();
    if (s_npop < (int)(sizeof(s_pop) / sizeof(s_pop[0]))) {
        s_pop[s_npop].t = (uint8_t)t;
        s_pop[s_npop].slot = (uint8_t)slot;
        s_npop++;
    }
    ESP_LOGI(TAG, "%s earned %s", r->owner, g_trophies[t].name);
    return true;
}

bool gear_unlocked(int slot, gear_id_t g)
{
    return trophy_has(slot, g_gear[g].unlock);
}

bool gear_on(int slot, gear_id_t g)
{
    const rec_t *r = mine(slot, false);
    return r && gear_unlocked(slot, g) && (r->gear & (1u << g));
}

void gear_toggle(int slot, gear_id_t g)
{
    rec_t *r = mine(slot, false);
    if (r && gear_unlocked(slot, g)) {
        r->gear ^= 1u << g;
        save();
    }
}

uint8_t gear_worn(int slot)
{
    uint8_t w = 0;
    for (int g = 0; g < GEAR_COUNT; g++) {
        if (gear_on(slot, (gear_id_t)g)) {
            w |= 1u << g;
        }
    }
    return w;
}

const char *const g_dance_names[DANCE_COUNT] = {"CLASSIC", "WINDMILL", "JUMPING JACKS", "ROBOT"};
static const int s_dance_unlock[DANCE_COUNT] = {-1, TR_COMBO_KING, TR_PARTY, TR_ALL_ROUNDER};

bool dance_unlocked(int slot, int dance)
{
    if (dance < 0 || dance >= DANCE_COUNT) {
        return false;
    }
    return s_dance_unlock[dance] < 0 || trophy_has(slot, (trophy_id_t)s_dance_unlock[dance]);
}

int dance_of(int slot)
{
    const rec_t *r = mine(slot, false);
    return (r && dance_unlocked(slot, r->dance)) ? r->dance : DANCE_CLASSIC;
}

void dance_next(int slot)
{
    rec_t *r = mine(slot, true);
    if (!r) {
        return;
    }
    for (int k = 1; k <= DANCE_COUNT; k++) {
        const int d = (r->dance + k) % DANCE_COUNT;
        if (dance_unlocked(slot, d)) {
            r->dance = (uint8_t)d;
            save();
            return;
        }
    }
}

uint32_t trophy_bits(int slot)
{
    const rec_t *r = mine(slot, false);
    return r ? r->got : 0;
}

void trophy_note(trophy_note_t n)
{
    if (n < NOTE_COUNT) {
        s_notes[n]++;
    }
}

int trophy_notes(trophy_note_t n)
{
    return n < NOTE_COUNT ? s_notes[n] : 0;
}

void trophy_notes_clear(void)
{
    memset(s_notes, 0, sizeof(s_notes));
}

bool trophy_popup_peek(trophy_id_t *t, int *slot)
{
    if (!s_npop) {
        return false;
    }
    *t = (trophy_id_t)s_pop[0].t;
    *slot = s_pop[0].slot;
    return true;
}

void trophy_popup_clear(void)
{
    s_npop = 0;
}

void trophy_popup_pop(void)
{
    if (s_npop) {
        memmove(&s_pop[0], &s_pop[1], sizeof(s_pop[0]) * (size_t)(s_npop - 1));
        s_npop--;
    }
}
