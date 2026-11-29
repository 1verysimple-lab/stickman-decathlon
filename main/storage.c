/*
 * NVS persistence for Kayak Race: personal bests, unlocked level, settings,
 * and a compact Personal Best Ghost Kayak trajectory (~320 bytes).
 */

#include <string.h>
#include "storage.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"

static const char *TAG = "storage";
#define NVS_NS "kayak"

static bool s_nvs_ready;

static void set_defaults(save_data_t *d)
{
    memset(d, 0, sizeof(*d));
    d->best_level = 1;
    d->haptics_on = true;
    d->audio_on = true;
}

void storage_init(save_data_t *out)
{
    set_defaults(out);

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "erasing NVS partition");
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed (%s) — running without saves", esp_err_to_name(err));
        return;
    }
    s_nvs_ready = true;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }

    int32_t lv = 1;
    if (nvs_get_i32(h, "level", &lv) == ESP_OK && lv >= 1 && lv <= 99) {
        out->best_level = lv;
    }
    nvs_get_u32(h, "sprint_ms", &out->best_sprint_ms);
    nvs_get_u32(h, "slalom_ms", &out->best_slalom_ms);
    nvs_get_u32(h, "endless_m", &out->best_endless_m);

    uint8_t flags = 0x03;
    if (nvs_get_u8(h, "flags", &flags) == ESP_OK) {
        out->haptics_on = (flags & 1) != 0;
        out->audio_on = (flags & 2) != 0;
    }

    size_t sz = sizeof(out->ghost_dm);
    if (nvs_get_blob(h, "ghost", out->ghost_dm, &sz) == ESP_OK && sz >= 2) {
        out->ghost_len = (uint16_t)(sz / sizeof(uint16_t));
        if (out->ghost_len > GHOST_MAX_SAMPLES) {
            out->ghost_len = GHOST_MAX_SAMPLES;
        }
    }
    nvs_close(h);
    ESP_LOGI(TAG, "loaded: lv=%ld sprint=%lums slalom=%lums endless=%lum ghost=%u",
             (long)out->best_level, (unsigned long)out->best_sprint_ms,
             (unsigned long)out->best_slalom_ms, (unsigned long)out->best_endless_m,
             (unsigned)out->ghost_len);
}

void storage_save(const save_data_t *d)
{
    if (!s_nvs_ready) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_i32(h, "level", d->best_level);
    nvs_set_u32(h, "sprint_ms", d->best_sprint_ms);
    nvs_set_u32(h, "slalom_ms", d->best_slalom_ms);
    nvs_set_u32(h, "endless_m", d->best_endless_m);
    uint8_t flags = (d->haptics_on ? 1 : 0) | (d->audio_on ? 2 : 0);
    nvs_set_u8(h, "flags", flags);
    if (d->ghost_len > 0) {
        nvs_set_blob(h, "ghost", d->ghost_dm, (size_t)d->ghost_len * sizeof(uint16_t));
    }
    nvs_commit(h);
    nvs_close(h);
}

float storage_ghost_dist(const save_data_t *d, float t)
{
    if (!d || d->ghost_len < 2 || t <= 0.0f) {
        return 0.0f;
    }
    float fidx = t / GHOST_DT;
    int i0 = (int)fidx;
    if (i0 >= d->ghost_len - 1) {
        return d->ghost_dm[d->ghost_len - 1] * 0.1f;
    }
    float frac = fidx - (float)i0;
    float d0 = d->ghost_dm[i0] * 0.1f;
    float d1 = d->ghost_dm[i0 + 1] * 0.1f;
    return d0 + (d1 - d0) * frac;
}
