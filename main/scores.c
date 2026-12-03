#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "scores.h"

static const char *TAG = "scores";
static score_table_t s_tab[EV_COUNT + 1];   /* last one = decathlon totals */

static void save(int ev);
static bool s_convert;   /* old-format tables found: rewrite them */

static void key_for(int ev, char *k)
{
    snprintf(k, 8, "hs%d", ev);
}

/* Could this result have been made under the event's current rules? Used once,
 * for tables from before the board kept track of rules: swim rules 2 is a 50 m
 * pool race (30 s and up); the old ring game's times were all well under that. */
static bool fits_new_rules(int ev, const score_entry_t *e)
{
    return ev == EV_SWIM && e->perf >= 30.0f;
}

/* Each table remembers the event's rules version. When an event changes enough
 * to bump it, its old local records go (they'd be uploaded as new-rules scores and
 * pace the rivals on a different game). */
static void check_rules(bool fresh)
{
    nvs_handle_t h;
    if (nvs_open("deca", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    bool dirty = false;
    for (int ev = 0; ev <= EV_COUNT; ev++) {   /* EV_COUNT: the decathlon totals */
        if (ev < EV_COUNT && !g_events[ev]) {
            continue;
        }
        const int rules = ev < EV_COUNT ? g_events[ev]->rules : DECA_RULES;
        char k[8];
        snprintf(k, sizeof(k), "rl%d", ev);
        uint8_t was = 0;
        const bool known = nvs_get_u8(h, k, &was) == ESP_OK;
        if (!known) {
            was = fresh ? (uint8_t)rules : 1;   /* new board: current; older tables: rules 1 */
        }
        if (was == rules) {
            if (!known) {
                nvs_set_u8(h, k, was);
                dirty = true;
            }
            continue;
        }
        score_table_t *t = &s_tab[ev];
        int n = 0;
        for (int i = 0; i < t->n; i++) {
            if (!known && ev < EV_COUNT && fits_new_rules(ev, &t->e[i])) {
                t->e[n++] = t->e[i];   /* already set under the new rules: keep */
            }
        }
        ESP_LOGW(TAG, "%s: rules %u -> %d, kept %d of %d local records", ev < EV_COUNT ? g_events[ev]->key : "deca", was,
                 rules, n, t->n);
        memset(&t->e[n], 0, sizeof(score_entry_t) * (SCORES_TOP - n));
        t->n = (uint8_t)n;
        nvs_set_u8(h, k, (uint8_t)rules);
        dirty = true;
        nvs_close(h);
        save(ev);
        if (nvs_open("deca", NVS_READWRITE, &h) != ESP_OK) {
            return;
        }
    }
    if (dirty) {
        nvs_commit(h);
    }
    nvs_close(h);
}

void scores_init(void)
{
    /* nvs_flash_init() is done by storage_init(); calling again is harmless. */
    nvs_flash_init();
    nvs_handle_t h;
    if (nvs_open("deca", NVS_READONLY, &h) != ESP_OK) {
        check_rules(true);   /* a brand-new board: its records are all current-rules */
        return;
    }
    for (int i = 0; i <= EV_COUNT; i++) {
        char k[8];
        key_for(i, k);
        /* v1 tables had 7-character names and no country: read and convert them */
        typedef struct { float perf; int32_t pts; char name[8]; } old_entry_t;
        struct { uint8_t n; old_entry_t e[SCORES_TOP]; } old;
        size_t len = sizeof(score_table_t);
        if (nvs_get_blob(h, k, &s_tab[i], &len) == ESP_OK && len == sizeof(score_table_t) &&
                s_tab[i].n <= SCORES_TOP) {
            continue;
        }
        memset(&s_tab[i], 0, sizeof(score_table_t));
        len = sizeof(old);
        if (nvs_get_blob(h, k, &old, &len) == ESP_OK && len == sizeof(old) && old.n <= SCORES_TOP) {
            s_tab[i].n = old.n;
            for (int j = 0; j < old.n; j++) {
                s_tab[i].e[j].perf = old.e[j].perf;
                s_tab[i].e[j].pts = old.e[j].pts;
                snprintf(s_tab[i].e[j].name, SCORE_NAME_LEN, "%.7s", old.e[j].name);
                s_tab[i].e[j].country = 255;
            }
            s_convert = true;
        }
    }
    uint8_t ver = 1;
    nvs_get_u8(h, "ver", &ver);
    nvs_close(h);
    if (s_convert) {
        for (int i = 0; i <= EV_COUNT; i++) {
            save(i);
        }
    }

    /* v2: event 9 changed from pole vault (metres) to archery (points).
     * v3: event 6 changed from 110 m hurdles (seconds) to high diving (points).
     * v4: event 4 changed from high jump (metres) to skateboard (points).
     * v5: event 5 changed from 400 m to swimming 200 m (different times).
     * v6: event 2 changed from long jump (metres) to track cycling (seconds).
     * v7: event 4 changed from skateboard (points) to discus (metres); the old
     *     ring-ball discus (event 7) became the hammer and keeps its records. */
    static const struct { uint8_t ver; int ev; } changed[] = {
        {2, EV_ARCHERY}, {3, EV_DIVING}, {4, EV_DISCUS}, {5, EV_SWIM}, {6, EV_CYCLE}, {7, EV_DISCUS},
    };
    const uint8_t latest = 7;
    if (ver < latest) {
        for (size_t i = 0; i < sizeof(changed) / sizeof(changed[0]); i++) {
            if (ver < changed[i].ver) {
                memset(&s_tab[changed[i].ev], 0, sizeof(score_table_t));
                save(changed[i].ev);
            }
        }
        if (nvs_open("deca", NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_u8(h, "ver", latest);
            nvs_commit(h);
            nvs_close(h);
        }
    }
    check_rules(false);
}

static void save(int ev)
{
    nvs_handle_t h;
    if (nvs_open("deca", NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "nvs open failed");
        return;
    }
    char k[8];
    key_for(ev, k);
    nvs_set_blob(h, k, &s_tab[ev], sizeof(score_table_t));
    nvs_commit(h);
    nvs_close(h);
}

const score_table_t *scores_get(int ev)
{
    return &s_tab[ev];
}

int scores_submit(int ev, float perf, int pts, const char *name, uint8_t country)
{
    if (ev < 0 || ev > EV_COUNT || perf < 0.0f) {
        return -1;
    }
    score_table_t *t = &s_tab[ev];
    /* Events rank by raw performance in their own direction (points cap out);
     * decathlon totals rank by points. */
    const event_def_t *def = ev < EV_COUNT ? g_events[ev] : NULL;
    int rank = t->n;
    for (int i = 0; i < t->n; i++) {
        const bool better = def ? (def->lower_better ? perf < t->e[i].perf : perf > t->e[i].perf)
                                : pts > t->e[i].pts;
        if (better) {
            rank = i;
            break;
        }
    }
    if (rank >= SCORES_TOP) {
        return -1;
    }
    int last = t->n < SCORES_TOP ? t->n : SCORES_TOP - 1;
    for (int i = last; i > rank; i--) {
        t->e[i] = t->e[i - 1];
    }
    t->e[rank].perf = perf;
    t->e[rank].pts = pts;
    snprintf(t->e[rank].name, SCORE_NAME_LEN, "%s", name ? name : "YOU");
    t->e[rank].country = country;
    if (t->n < SCORES_TOP) {
        t->n++;
    }
    save(ev);
    return rank;
}

void scores_clear_all(void)
{
    memset(s_tab, 0, sizeof(s_tab));
    for (int i = 0; i <= EV_COUNT; i++) {
        save(i);
    }
}
