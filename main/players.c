#include <stdio.h>
#include <string.h>
#include "nvs.h"
#include "esp_log.h"
#include "countries.h"
#include "players.h"

static const char *TAG = "players";

static struct {
    player_t p[PLAYER_MAX];
    int8_t active;
} s_pl;

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open("deca", NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "nvs open failed");
        return;
    }
    nvs_set_blob(h, "players", &s_pl, sizeof(s_pl));
    nvs_commit(h);
    nvs_close(h);
}

void players_init(void)
{
    memset(&s_pl, 0, sizeof(s_pl));
    s_pl.active = -1;
    nvs_handle_t h;
    if (nvs_open("deca", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_pl);
        if (nvs_get_blob(h, "players", &s_pl, &len) != ESP_OK || len != sizeof(s_pl)) {
            memset(&s_pl, 0, sizeof(s_pl));
            s_pl.active = -1;
        }
        nvs_close(h);
    }
    for (int i = 0; i < PLAYER_MAX; i++) {
        s_pl.p[i].name[PLAYER_NAME_LEN] = 0;
        if (s_pl.p[i].country >= g_country_count) {
            s_pl.p[i].country = COUNTRY_NONE;
        }
    }
    if (s_pl.active >= PLAYER_MAX || (s_pl.active >= 0 && !s_pl.p[s_pl.active].name[0])) {
        s_pl.active = -1;
    }
}

const player_t *player_get(int i)
{
    return (i >= 0 && i < PLAYER_MAX) ? &s_pl.p[i] : NULL;
}

const player_t *player_active(void)
{
    return s_pl.active >= 0 ? &s_pl.p[s_pl.active] : NULL;
}

int player_active_index(void)
{
    return s_pl.active;
}

void player_set_active(int i)
{
    if (i >= 0 && i < PLAYER_MAX && s_pl.p[i].name[0]) {
        s_pl.active = (int8_t)i;
        save();
    }
}

void player_save(int i, const char *name, uint8_t country)
{
    if (i < 0 || i >= PLAYER_MAX) {
        return;
    }
    snprintf(s_pl.p[i].name, sizeof(s_pl.p[i].name), "%s", name);
    s_pl.p[i].country = country;
    s_pl.active = (int8_t)i;
    save();
}

void player_delete(int i)
{
    if (i < 0 || i >= PLAYER_MAX) {
        return;
    }
    memset(&s_pl.p[i], 0, sizeof(player_t));
    s_pl.p[i].country = COUNTRY_NONE;
    if (s_pl.active == i) {
        s_pl.active = -1;
        for (int k = 0; k < PLAYER_MAX; k++) {
            if (s_pl.p[k].name[0]) {
                s_pl.active = (int8_t)k;
                break;
            }
        }
    }
    save();
}

int player_free_slot(void)
{
    for (int i = 0; i < PLAYER_MAX; i++) {
        if (!s_pl.p[i].name[0]) {
            return i;
        }
    }
    return -1;
}
