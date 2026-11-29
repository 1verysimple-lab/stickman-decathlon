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
    bool migrate = false;
    if (nvs_open("deca", NVS_READONLY, &h) == ESP_OK) {
        /* v1 saves held 4 slots + active; newer ones PLAYER_MAX slots + active */
        uint8_t raw[sizeof(s_pl) + 16];
        size_t len = sizeof(raw);
        if (nvs_get_blob(h, "players", raw, &len) == ESP_OK && len >= sizeof(player_t) + 1 &&
                (len - 1) % sizeof(player_t) == 0) {
            int n = (int)((len - 1) / sizeof(player_t));
            n = n > PLAYER_MAX ? PLAYER_MAX : n;
            memcpy(s_pl.p, raw, n * sizeof(player_t));
            s_pl.active = (int8_t)raw[len - 1];
            for (int i = n; i < PLAYER_MAX; i++) {
                s_pl.p[i].country = COUNTRY_NONE;
            }
            migrate = n != PLAYER_MAX;
        }
        nvs_close(h);
        if (migrate) {
            ESP_LOGI(TAG, "athletes: old save -> %d slots", PLAYER_MAX);
            save();
        }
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
