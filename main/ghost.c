/*
 * Ghost racing: record, keep, pick and replay distance-over-time runs.
 * See ghost.h.
 */

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "event.h"
#include "ghost.h"

static const char *TAG = "ghost";

#define HDR_SIZE offsetof(ghost_t, dm)
#define ENC_BASE '0'      /* wire format: one char per sample = '0' + delta in dm (0..63) */
#define ENC_MAX  63
#define MAX_UP   32       /* PB ghosts per sync */

static ghost_t *s_rec;    /* the run being recorded (PSRAM) */
static ghost_t *s_act;    /* the ghost being raced (PSRAM) */
static ghost_t *s_tmp;    /* scratch (PSRAM) */
static bool s_act_ok;
static float s_rec_t, s_rec_d;
static char s_label[24];
static char s_sent_keys[MAX_UP][16];
static int s_nsent;

void ghost_init(void)
{
    s_rec = heap_caps_calloc(1, sizeof(ghost_t), MALLOC_CAP_SPIRAM);
    s_act = heap_caps_calloc(1, sizeof(ghost_t), MALLOC_CAP_SPIRAM);
    s_tmp = heap_caps_calloc(1, sizeof(ghost_t), MALLOC_CAP_SPIRAM);
}

bool ghost_is_race(int ev)
{
    return ev == EV_100M || ev == EV_CYCLE || ev == EV_SWIM || ev == EV_KAYAK;
}

/* ---------- storage ---------- */

static bool load(const char *ns, const char *key, ghost_t *g)
{
    nvs_handle_t h;
    if (!g || nvs_open_from_partition("lb", ns, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t len = sizeof(ghost_t);
    const bool ok = nvs_get_blob(h, key, g, &len) == ESP_OK && len >= HDR_SIZE + 4 &&
                    g->n >= 2 && g->n <= GH_MAX && len == HDR_SIZE + g->n * sizeof(uint16_t);
    nvs_close(h);
    if (ok) {
        g->tag[sizeof(g->tag) - 1] = 0;
        g->cc[sizeof(g->cc) - 1] = 0;
    }
    return ok;
}

static void save(const char *ns, const char *key, const ghost_t *g)
{
    nvs_handle_t h;
    if (nvs_open_from_partition("lb", ns, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_set_blob(h, key, g, HDR_SIZE + g->n * sizeof(uint16_t)) != ESP_OK || nvs_commit(h) != ESP_OK) {
        ESP_LOGW(TAG, "could not save %s/%s", ns, key);
    }
    nvs_close(h);
}

static void key_pb(char *k, int ev, int slot) { snprintf(k, 16, "p%d_%d", ev, slot); }

static void key_dl(char *k, char kind, int ev, const char *cc)
{
    if (kind == 'W') {
        snprintf(k, 16, "w%d", ev);
    } else {
        snprintf(k, 16, "%c%d%.2s", kind == 'N' ? 'n' : 'r', ev, cc ? cc : "");
    }
}

/* ---------- recording ---------- */

void ghost_rec_begin(void)
{
    if (s_rec) {
        s_rec->n = 0;
        s_rec->fin = -1.0f;
    }
    s_rec_t = 0.0f;
    s_rec_d = 0.0f;
}

void ghost_rec(float t, float d)
{
    if (!s_rec) {
        return;
    }
    /* one sample at every multiple of GH_DT, interpolated between frames */
    while (s_rec->n < GH_MAX) {
        const float tk = s_rec->n * GH_DT;
        if (tk > t) {
            break;
        }
        const float dk = t > s_rec_t ? s_rec_d + (d - s_rec_d) * (tk - s_rec_t) / (t - s_rec_t) : d;
        s_rec->dm[s_rec->n++] = (uint16_t)fminf(fmaxf(dk * 10.0f, 0.0f), 65000.0f);
    }
    s_rec_t = t;
    s_rec_d = d;
}

void ghost_finish(int ev, int slot, float fin, const char *tag, const char *cc)
{
    if (!s_rec || !s_tmp || !ghost_is_race(ev) || fin <= 0.0f || slot < 0 || !g_events[ev]) {
        return;
    }
    /* keep the run up to just past the line */
    const int keep = (int)ceilf(fin / GH_DT) + 2;
    if (s_rec->n > keep) {
        s_rec->n = (uint16_t)keep;
    }
    if (s_rec->n < 5) {
        return;
    }
    char k[16];
    key_pb(k, ev, slot);
    const bool have = load("gh", k, s_tmp) && !strcmp(s_tmp->tag, tag) && !strcmp(s_tmp->cc, cc) &&
                      s_tmp->rules == g_events[ev]->rules;
    if (have && s_tmp->fin <= fin) {
        return;   /* the old ghost is faster */
    }
    s_rec->fin = fin;
    s_rec->sent = 0;
    s_rec->rules = (uint8_t)g_events[ev]->rules;
    snprintf(s_rec->tag, sizeof(s_rec->tag), "%s", tag);
    snprintf(s_rec->cc, sizeof(s_rec->cc), "%s", cc);
    save("gh", k, s_rec);
    ESP_LOGI(TAG, "new PB ghost %s: %s %.2f s, %u samples", k, tag, fin, s_rec->n);
}

void ghost_forget_slot(int slot)
{
    nvs_handle_t h;
    if (nvs_open_from_partition("lb", "gh", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    for (int ev = 0; ev < EV_COUNT; ev++) {
        char k[16];
        key_pb(k, ev, slot);
        nvs_erase_key(h, k);
    }
    nvs_commit(h);
    nvs_close(h);
}

/* ---------- racing ---------- */

void ghost_select(int ev, opp_mode_t mode, int slot, const char *tag, const char *cc)
{
    s_act_ok = false;
    s_label[0] = 0;
    if (!s_act || !ghost_is_race(ev) || !g_events[ev]) {
        return;
    }
    char k[16];
    if (mode == OPP_PB) {
        key_pb(k, ev, slot);
        s_act_ok = load("gh", k, s_act) && !strcmp(s_act->tag, tag) && !strcmp(s_act->cc, cc);
        snprintf(s_label, sizeof(s_label), "YOUR PB");
    } else {
        const char kind = mode == OPP_WORLD ? 'W' : mode == OPP_NATION ? 'N' : 'R';
        key_dl(k, kind, ev, cc);
        s_act_ok = load("ghd", k, s_act);
        snprintf(s_label, sizeof(s_label), "%s %s", kind == 'W' ? "WR" : kind == 'N' ? "NR" : "RR", s_act->tag);
    }
    if (s_act_ok && s_act->rules != g_events[ev]->rules) {
        s_act_ok = false;   /* recorded under different event rules */
    }
    ESP_LOGI(TAG, "race %s: ghost %s%s", g_events[ev]->key, k, s_act_ok ? "" : " (none)");
}

const ghost_t *ghost_active(void) { return s_act_ok ? s_act : NULL; }
const char *ghost_label(void) { return s_label; }

float ghost_dist(const ghost_t *g, float t)
{
    if (t <= 0.0f) {
        return g->dm[0] * 0.1f;
    }
    const float k = t / GH_DT;
    const int i = (int)k;
    if (i < g->n - 1) {
        return (g->dm[i] + (g->dm[i + 1] - g->dm[i]) * (k - i)) * 0.1f;
    }
    /* past the recording: coast to a stop over ~1.2 s */
    const float last = g->dm[g->n - 1] * 0.1f;
    const float v = (g->dm[g->n - 1] - g->dm[g->n - 2]) * 0.1f / GH_DT;
    const float over = fminf(t - (g->n - 1) * GH_DT, 1.2f);
    return last + v * over * (1.0f - over / 2.4f);
}

/* ---------- online ---------- */

int ghost_upload_lines(char *buf, int room)
{
    int len = 0;
    s_nsent = 0;
    if (!s_tmp) {
        return 0;
    }
    for (int ev = 0; ev < EV_COUNT; ev++) {
        if (!ghost_is_race(ev) || !g_events[ev]) {
            continue;
        }
        for (int slot = 0; slot < 8 && s_nsent < MAX_UP; slot++) {
            char k[16];
            key_pb(k, ev, slot);
            if (!load("gh", k, s_tmp) || s_tmp->sent || s_tmp->rules != g_events[ev]->rules) {
                continue;
            }
            if (len + 64 + s_tmp->n >= room) {
                return len;   /* the rest go next time */
            }
            char tag[9];
            snprintf(tag, sizeof(tag), "%s", s_tmp->tag);
            for (char *p = tag; *p; p++) {
                if (*p == ' ') {
                    *p = '_';
                }
            }
            len += snprintf(buf + len, room - len, "G %s %d %s %s %.3f ", g_events[ev]->key, s_tmp->rules, tag,
                            s_tmp->cc, s_tmp->fin);
            int prev = 0;
            for (int i = 0; i < s_tmp->n; i++) {
                int dlt = s_tmp->dm[i] - prev;
                dlt = dlt < 0 ? 0 : dlt > ENC_MAX ? ENC_MAX : dlt;
                prev += dlt;   /* the receiver rebuilds exactly this */
                buf[len++] = (char)(ENC_BASE + dlt);
            }
            buf[len++] = '\n';
            buf[len] = 0;
            snprintf(s_sent_keys[s_nsent++], sizeof(s_sent_keys[0]), "%s", k);
        }
    }
    return len;
}

void ghost_upload_done(void)
{
    for (int i = 0; i < s_nsent; i++) {
        if (load("gh", s_sent_keys[i], s_tmp)) {
            s_tmp->sent = 1;
            save("gh", s_sent_keys[i], s_tmp);
        }
    }
    if (s_nsent) {
        ESP_LOGI(TAG, "%d PB ghost(s) uploaded", s_nsent);
    }
    s_nsent = 0;
}

void ghost_downloads_clear(void)
{
    nvs_handle_t h;
    if (nvs_open_from_partition("lb", "ghd", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
}

void ghost_download(char kind, const char *evkey, int rules, const char *askcc, const char *tag, const char *cc,
                    float fin, const char *data)
{
    int ev = -1;
    for (int i = 0; i < EV_COUNT; i++) {
        if (g_events[i] && g_events[i]->key && !strcmp(g_events[i]->key, evkey)) {
            ev = i;
        }
    }
    if (ev < 0 || !ghost_is_race(ev) || !s_tmp) {
        return;
    }
    memset(s_tmp, 0, HDR_SIZE);
    int prev = 0;
    for (const char *p = data; *p && s_tmp->n < GH_MAX; p++) {
        const int dlt = *p - ENC_BASE;
        if (dlt < 0 || dlt > ENC_MAX) {
            return;   /* damaged */
        }
        prev += dlt;
        s_tmp->dm[s_tmp->n++] = (uint16_t)prev;
    }
    if (s_tmp->n < 5) {
        return;
    }
    s_tmp->fin = fin;
    s_tmp->rules = (uint8_t)rules;
    s_tmp->sent = 1;
    snprintf(s_tmp->tag, sizeof(s_tmp->tag), "%s", tag);
    for (char *p = s_tmp->tag; *p; p++) {
        if (*p == '_') {
            *p = ' ';
        }
    }
    snprintf(s_tmp->cc, sizeof(s_tmp->cc), "%s", cc);
    char k[16];
    key_dl(k, kind, ev, askcc);
    save("ghd", k, s_tmp);
}
