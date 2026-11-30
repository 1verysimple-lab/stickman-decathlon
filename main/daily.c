/*
 * Daily challenge: tries, bests and the streak. See daily.h.
 */

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "nvs.h"
#include "countries.h"
#include "players.h"
#include "daily.h"

static const char *TAG = "daily";

static struct {
    uint32_t day;                   /* the challenge day these tries belong to (0 = none yet) */
    uint8_t tries[PLAYER_MAX];
    float best[PLAYER_MAX];         /* < 0 = no valid result */
    char owner[PLAYER_MAX][PLAYER_NAME_LEN + 1];   /* whose tries these are (slots get reused) */
    uint32_t last_day;              /* last day with a try */
    uint16_t streak;
} D;

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open("daily", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "d", &D, sizeof(D));
        nvs_commit(h);
        nvs_close(h);
    }
}

static void clear_tries(void)
{
    memset(D.tries, 0, sizeof(D.tries));
    memset(D.owner, 0, sizeof(D.owner));
    for (int i = 0; i < PLAYER_MAX; i++) {
        D.best[i] = -1.0f;
    }
}

void daily_init(void)
{
    memset(&D, 0, sizeof(D));
    clear_tries();
    nvs_handle_t h;
    if (nvs_open("daily", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(D);
        if (nvs_get_blob(h, "d", &D, &len) != ESP_OK || len != sizeof(D)) {
            memset(&D, 0, sizeof(D));
            clear_tries();
        }
        nvs_close(h);
    }
}

void daily_set_day(uint32_t day)
{
    if (day && day != D.day) {
        D.day = day;
        clear_tries();
        save();
        ESP_LOGI(TAG, "new challenge day %lu", (unsigned long)day);
    }
}

uint32_t daily_day(void) { return D.day; }

/* do this slot's tries belong to the athlete in it now? */
static bool mine(int slot)
{
    const player_t *p = player_get(slot);
    return p && p->name[0] && !strcmp(D.owner[slot], p->name);
}

int daily_tries_left(int slot)
{
    if (slot < 0 || slot >= PLAYER_MAX || !D.day) {
        return 0;
    }
    if (!mine(slot)) {
        return DAILY_TRIES;   /* a different athlete now: fresh tries */
    }
    return D.tries[slot] >= DAILY_TRIES ? 0 : DAILY_TRIES - D.tries[slot];
}

float daily_best(int slot)
{
    return (slot >= 0 && slot < PLAYER_MAX && mine(slot)) ? D.best[slot] : -1.0f;
}

void daily_record(int slot, float perf, bool lower_better)
{
    if (slot < 0 || slot >= PLAYER_MAX || !D.day) {
        return;
    }
    if (!mine(slot)) {
        D.tries[slot] = 0;
        D.best[slot] = -1.0f;
        snprintf(D.owner[slot], sizeof(D.owner[slot]), "%s", player_get(slot)->name);
    }
    if (D.tries[slot] >= DAILY_TRIES) {
        return;
    }
    D.tries[slot]++;
    if (perf >= 0.0f && (D.best[slot] < 0.0f || (lower_better ? perf < D.best[slot] : perf > D.best[slot]))) {
        D.best[slot] = perf;
    }
    /* streak: days in a row this board played */
    if (D.last_day + 1 == D.day) {
        D.streak++;
    } else if (D.last_day != D.day) {
        D.streak = 1;
    }
    D.last_day = D.day;
    save();
}

int daily_streak(void)
{
    return (D.day && D.last_day + 1 >= D.day) ? D.streak : 0;
}

int daily_upload_lines(char *buf, int room, const char *evkey, int rules)
{
    int len = 0;
    if (!D.day || !evkey) {
        return 0;
    }
    for (int i = 0; i < PLAYER_MAX && len < room - 64; i++) {
        const player_t *p = player_get(i);
        if (!p || !p->name[0] || p->country >= g_country_count || !mine(i) || D.best[i] < 0.0f) {
            continue;
        }
        char tag[PLAYER_NAME_LEN + 1];
        snprintf(tag, sizeof(tag), "%s", p->name);
        for (char *c = tag; *c; c++) {
            if (*c == ' ') {
                *c = '_';
            }
        }
        len += snprintf(buf + len, room - len, "Y %lu %s %d %s %s %.3f\n", (unsigned long)D.day, evkey, rules, tag,
                        g_countries[p->country].code, D.best[i]);
    }
    return len;
}
