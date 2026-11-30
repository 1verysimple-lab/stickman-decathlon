#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_tls.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_app_desc.h"
#include "esp_https_ota.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sha256.h"
#include "scores.h"
#include "countries.h"
#include "players.h"
#include "online.h"
#include "ghost.h"
#include "daily.h"
#include "trophies.h"

static const char *TAG = "online";

/* The leaderboard server (Cloudflare Worker, see server/). Empty = not set up
 * yet: the sync screen says so instead of trying. Override at build time with
 * -DONLINE_API=... or per board in NVS ("net"/"api"). */
#ifndef ONLINE_API
#define ONLINE_API ""
#endif

#define CONNECT_TIMEOUT_MS 25000
#define HTTP_TIMEOUT_MS    10000
#define RESP_MAX           32768   /* the reply carries record ghosts too */
#define POW_BITS           18
#define BODY_MAX           20480   /* sync upload: records + PB ghosts */
#define DECA_RULES         1       /* decathlon totals ("deca"): bump if the points tables change */
/* firmware updates come from the website (GitHub Pages): version.json + the app image */
#define UPDATE_BASE "https://1verysimple-lab.github.io/stickman-decathlon/firmware/"
#define TASK_STACK         16384   /* internal RAM: the task writes NVS; TLS handshake + PSA need room */

/* ---------- cache layout (lb partition) ---------- */

typedef struct {
    float perf;
    char tag[9];
    char cc[3];
} rec_t;

typedef struct {
    char key[8];
    uint8_t rules, nw, nn, nr;
    rec_t world[3];
    rec_t nation[PLAYER_MAX];   /* cc inside rec_t says which nation */
    rec_t region[PLAYER_MAX];   /* cc = a country of that region (for the name) */
} lb_event_t;

typedef struct {
    uint32_t magic, fetched;
    uint8_t n;
    lb_event_t ev[EV_COUNT];
    struct {
        uint32_t day;            /* UTC day number, 0 = none */
        char ev[8];              /* event key */
        uint8_t twist;           /* twist_t */
        uint8_t n;
        rec_t top[5];            /* today's leaders at the last sync */
    } daily;
} lb_cache_t;

#define LB_MAGIC 0x4C424332u   /* "LBC2": + daily challenge */

/* ---------- state ---------- */

static struct {
    volatile online_state_t st;
    const char *volatile msg;
    volatile float prog;
    volatile bool cancel;
    char ssid[33], pass[65];
    char api[96];
    char dev_id[33], dev_key[65];
    uint32_t last_sync;
    wifi_ap_t aps[12];
    volatile int naps;
    lb_cache_t *cache;           /* PSRAM */
    bool cache_ok;
    /* job */
    bool job_sync, job_update;
    /* firmware update offered by the website ("" = none newer) */
    char upd_ver[16];
    uint32_t upd_bytes;
    EventGroupHandle_t eg;
    esp_netif_t *netif;
    int retries;
    uint8_t disc_reason;         /* last Wi-Fi disconnect reason */
    char detail[48];             /* second status line: the exact cause of a failure */
    esp_event_handler_instance_t h_wifi, h_ip;
    char *resp;                  /* PSRAM */
    int resp_len;
} O;

#define BIT_UP   BIT0
#define BIT_FAIL BIT1

/* ---------- regions (same table as the server) ---------- */

static const struct { const char *cc, *region; } s_regions[] = {
    {"se", "nordic"}, {"no", "nordic"}, {"dk", "nordic"}, {"fi", "nordic"}, {"is", "nordic"}, {"ee", "nordic"},
    {"gb", "europe"}, {"de", "europe"}, {"fr", "europe"}, {"it", "europe"}, {"es", "europe"}, {"nl", "europe"},
    {"be", "europe"}, {"pl", "europe"}, {"pt", "europe"}, {"ie", "europe"}, {"at", "europe"}, {"hu", "europe"},
    {"ua", "europe"}, {"gr", "europe"}, {"tr", "europe"},
    {"us", "americas"}, {"ca", "americas"}, {"mx", "americas"}, {"br", "americas"}, {"ar", "americas"},
    {"jp", "asiapac"}, {"kr", "asiapac"}, {"cn", "asiapac"}, {"in", "asiapac"}, {"au", "asiapac"},
};

const char *online_region_of(const char *cc)
{
    for (size_t i = 0; cc && i < sizeof(s_regions) / sizeof(s_regions[0]); i++) {
        if (!strcmp(s_regions[i].cc, cc)) {
            return s_regions[i].region;
        }
    }
    return NULL;
}

const char *online_region_name(const char *cc)
{
    const char *r = online_region_of(cc);
    if (!r) {
        return "REGION";
    }
    return !strcmp(r, "nordic") ? "NORDIC" : !strcmp(r, "europe") ? "EUROPE" : !strcmp(r, "americas") ? "AMERICAS" : "ASIA-PACIFIC";
}

static int ver_cmp(const char *a, const char *b);

/* ---------- NVS ---------- */

static void load_str(nvs_handle_t h, const char *k, char *out, size_t n)
{
    size_t len = n;
    if (nvs_get_str(h, k, out, &len) != ESP_OK) {
        out[0] = 0;
    }
}

static void save_net(void)
{
    nvs_handle_t h;
    if (nvs_open("net", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_str(h, "ssid", O.ssid);
    nvs_set_str(h, "pass", O.pass);
    nvs_set_str(h, "id", O.dev_id);
    nvs_set_str(h, "key", O.dev_key);
    nvs_set_u32(h, "last", O.last_sync);
    nvs_set_str(h, "upd", O.upd_ver);
    nvs_set_u32(h, "updb", O.upd_bytes);
    nvs_commit(h);
    nvs_close(h);
}

static void load_cache(void)
{
    O.cache_ok = false;
    nvs_handle_t h;
    if (nvs_open_from_partition("lb", "lb", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    size_t len = sizeof(lb_cache_t);
    if (nvs_get_blob(h, "c", O.cache, &len) == ESP_OK && len == sizeof(lb_cache_t) && O.cache->magic == LB_MAGIC) {
        O.cache_ok = true;
    }
    nvs_close(h);
}

static bool save_cache(const lb_cache_t *c)
{
    /* one NVS blob write is atomic: power loss keeps the old cache */
    nvs_handle_t h;
    if (nvs_open_from_partition("lb", "lb", NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    const bool ok = nvs_set_blob(h, "c", c, sizeof(*c)) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

void online_init(void)
{
    memset(&O, 0, sizeof(O));
    O.cache = heap_caps_calloc(1, sizeof(lb_cache_t), MALLOC_CAP_SPIRAM);
    O.eg = xEventGroupCreate();
    if (nvs_flash_init_partition("lb") != ESP_OK) {
        nvs_flash_erase_partition("lb");
        nvs_flash_init_partition("lb");
    }
    nvs_handle_t h;
    if (nvs_open("net", NVS_READONLY, &h) == ESP_OK) {
        load_str(h, "ssid", O.ssid, sizeof(O.ssid));
        load_str(h, "pass", O.pass, sizeof(O.pass));
        load_str(h, "id", O.dev_id, sizeof(O.dev_id));
        load_str(h, "key", O.dev_key, sizeof(O.dev_key));
        load_str(h, "api", O.api, sizeof(O.api));
        nvs_get_u32(h, "last", &O.last_sync);
        load_str(h, "upd", O.upd_ver, sizeof(O.upd_ver));
        nvs_get_u32(h, "updb", &O.upd_bytes);
        nvs_close(h);
    }
    if (!O.api[0]) {
        snprintf(O.api, sizeof(O.api), "%s", ONLINE_API);
    }
    if (O.upd_ver[0] && ver_cmp(O.upd_ver, esp_app_get_description()->version) <= 0) {
        O.upd_ver[0] = 0;   /* already running it (or newer) */
    }
    if (O.cache) {
        load_cache();
    }
    /* SHA-256 self-test ("abc") so a broken hash never signs garbage */
    uint8_t d[32];
    char hx[65];
    sd_sha256("abc", 3, d);
    sd_hex32(d, hx);
    if (strcmp(hx, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")) {
        ESP_LOGE(TAG, "sha256 self-test FAILED: %s", hx);
    }
    ESP_LOGI(TAG, "wifi '%s', device %s, cache %s, api '%s'", O.ssid, O.dev_id[0] ? "registered" : "new",
             O.cache_ok ? "yes" : "no", O.api);
}

online_state_t online_state(void) { return O.st; }
const char *online_msg(void) { return O.msg ? O.msg : ""; }
const char *online_detail(void) { return O.detail; }
float online_progress(void) { return O.prog; }
void online_cancel(void) { O.cancel = true; }
const char *online_ssid(void) { return O.ssid; }
uint32_t online_last_sync(void) { return O.last_sync; }
bool online_server_configured(void) { return O.api[0] != 0; }
const char *online_api(void) { return O.api; }
bool online_have_cache(void) { return O.cache_ok; }
int online_scan_count(void) { return O.naps; }
const wifi_ap_t *online_scan_ap(int i) { return (i >= 0 && i < O.naps) ? &O.aps[i] : NULL; }

void online_ack(void)
{
    if (O.st != ON_BUSY) {
        O.st = ON_IDLE;
        O.msg = NULL;
        O.detail[0] = 0;
    }
}

void online_set_wifi(const char *ssid, const char *pass)
{
    snprintf(O.ssid, sizeof(O.ssid), "%s", ssid);
    snprintf(O.pass, sizeof(O.pass), "%s", pass);
    save_net();
}

/* ---------- Wi-Fi bring-up / tear-down ---------- */

static volatile bool s_stopping;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_stopping) {
            return;   /* our own switch-off, not a failure */
        }
        const wifi_event_sta_disconnected_t *d = data;
        O.disc_reason = d ? d->reason : 0;
        ESP_LOGW(TAG, "wifi disconnected, reason %u (try %d)", O.disc_reason, O.retries);
        /* a sleeping hotspot ("not found") needs a few seconds to wake: try longer */
        const int tries = O.disc_reason == WIFI_REASON_NO_AP_FOUND ? 6 : 3;
        if (O.retries++ < tries && !O.cancel) {
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(O.eg, BIT_FAIL);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        /* Phone / PC hotspots (Windows Mobile Hotspot especially) often hand out no
         * usable DNS server. Keep the router's, add public ones behind it. */
        const ip_event_got_ip_t *g = data;
        esp_netif_dns_info_t dns = {0};
        esp_netif_get_dns_info(O.netif, ESP_NETIF_DNS_MAIN, &dns);
        if (dns.ip.u_addr.ip4.addr == 0 && g) {
            dns.ip.type = ESP_IPADDR_TYPE_V4;
            dns.ip.u_addr.ip4.addr = g->ip_info.gw.addr;   /* most routers answer DNS themselves */
            esp_netif_set_dns_info(O.netif, ESP_NETIF_DNS_MAIN, &dns);
        }
        ESP_LOGI(TAG, "dns main " IPSTR, IP2STR(&dns.ip.u_addr.ip4));
        esp_netif_dns_info_t b = {.ip = {.type = ESP_IPADDR_TYPE_V4}};
        b.ip.u_addr.ip4.addr = ESP_IP4TOADDR(1, 1, 1, 1);
        esp_netif_set_dns_info(O.netif, ESP_NETIF_DNS_BACKUP, &b);
        b.ip.u_addr.ip4.addr = ESP_IP4TOADDR(8, 8, 8, 8);
        esp_netif_set_dns_info(O.netif, ESP_NETIF_DNS_FALLBACK, &b);
        xEventGroupSetBits(O.eg, BIT_UP);
    }
}

/* The driver + netif are set up once and then kept: only the radio goes on and off.
 * (Tearing them down and rebuilding them for every sync made the 2nd sync fail.) */
static bool wifi_up(void)
{
    static bool ready;
    ESP_LOGI(TAG, "wifi on: internal free %u, psram free %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (!ready) {
        esp_netif_init();
        esp_event_loop_create_default();
        O.netif = esp_netif_create_default_wifi_sta();
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        const esp_err_t e = esp_wifi_init(&cfg);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "esp_wifi_init: %s", esp_err_to_name(e));
            snprintf(O.detail, sizeof(O.detail), "%.40s", esp_err_to_name(e));
            return false;
        }
        esp_wifi_set_storage(WIFI_STORAGE_RAM);
        esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, &O.h_wifi);
        esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL, &O.h_ip);
        esp_wifi_set_mode(WIFI_MODE_STA);
        ready = true;
    }
    s_stopping = false;
    const esp_err_t e = esp_wifi_start();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start: %s", esp_err_to_name(e));
        snprintf(O.detail, sizeof(O.detail), "%.40s", esp_err_to_name(e));
    }
    return e == ESP_OK;
}

static void wifi_down(void)
{
    s_stopping = true;   /* the disconnect below must not trigger a reconnect */
    esp_wifi_disconnect();
    esp_wifi_stop();
    ESP_LOGI(TAG, "wifi off: internal free %u, psram free %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static bool wifi_connect(void)
{
    wifi_config_t wc = {0};
    /* SSIDs may use all 32 bytes and passwords all 64 (no terminator needed) */
    memcpy(wc.sta.ssid, O.ssid, strnlen(O.ssid, sizeof(wc.sta.ssid)));
    memcpy(wc.sta.password, O.pass, strnlen(O.pass, sizeof(wc.sta.password)));
    wc.sta.threshold.authmode = O.pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;            /* WPA3 / WPA2-WPA3 mixed routers */
    wc.sta.pmf_cfg.required = false;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN; /* strongest AP of that name, not the first */
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    O.disc_reason = 0;
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    xEventGroupClearBits(O.eg, BIT_UP | BIT_FAIL);
    O.retries = 0;
    esp_wifi_connect();
    for (int waited = 0; waited < CONNECT_TIMEOUT_MS && !O.cancel; waited += 250) {
        const EventBits_t b = xEventGroupWaitBits(O.eg, BIT_UP | BIT_FAIL, pdFALSE, pdFALSE, pdMS_TO_TICKS(250));
        if (b & BIT_UP) {
            return true;
        }
        if (b & BIT_FAIL) {
            return false;
        }
        O.prog = 0.1f + 0.25f * waited / CONNECT_TIMEOUT_MS;
    }
    return false;
}

/* ---------- HTTP ---------- */

static esp_err_t on_http(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_DATA && O.resp) {
        const int room = RESP_MAX - 1 - O.resp_len;
        const int n = e->data_len < room ? e->data_len : room;
        if (n > 0) {
            memcpy(O.resp + O.resp_len, e->data, n);
            O.resp_len += n;
            O.resp[O.resp_len] = 0;
        }
    }
    return ESP_OK;
}

/* One request on a kept-alive client. Returns the HTTP status (0 = network error). */
static int http(esp_http_client_handle_t c, esp_http_client_method_t m, const char *path, const char *body,
                const char *sig)
{
    char url[160];
    snprintf(url, sizeof(url), "%s%s", O.api, path);
    esp_http_client_set_url(c, url);
    esp_http_client_set_method(c, m);
    esp_http_client_set_header(c, "Content-Type", "text/plain");
    if (sig) {
        esp_http_client_set_header(c, "X-Dev", O.dev_id);
        esp_http_client_set_header(c, "X-Sig", sig);
    } else {
        esp_http_client_delete_header(c, "X-Dev");
        esp_http_client_delete_header(c, "X-Sig");
    }
    esp_http_client_set_post_field(c, body, body ? (int)strlen(body) : 0);
    O.resp_len = 0;
    O.resp[0] = 0;
    const esp_err_t err = esp_http_client_perform(c);
    if (err != ESP_OK) {
        int tls_code = 0, tls_flags = 0;
        const esp_err_t tls = esp_http_client_get_and_clear_last_tls_error(c, &tls_code, &tls_flags);
        ESP_LOGW(TAG, "%s %s: %s, tls %s code -0x%04X flags 0x%X", m == HTTP_METHOD_GET ? "GET" : "POST", path,
                 esp_err_to_name(err), esp_err_to_name(tls), (unsigned)-tls_code, (unsigned)tls_flags);
        if (tls == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) {
            snprintf(O.detail, sizeof(O.detail), "NO INTERNET? (DNS FAILED)");
        } else if (tls == ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST || tls == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT) {
            snprintf(O.detail, sizeof(O.detail), "NO ROUTE TO SERVER (%s)", tls == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT ? "TIMEOUT" : "REFUSED");
        } else if (tls_flags) {
            snprintf(O.detail, sizeof(O.detail), "CERTIFICATE REJECTED (0x%X)", (unsigned)tls_flags);
        } else if (tls_code) {
            snprintf(O.detail, sizeof(O.detail), "SECURE LINK FAILED -0x%04X", (unsigned)-tls_code);
        } else {
            snprintf(O.detail, sizeof(O.detail), "%.40s", esp_err_to_name(err));
        }
        return 0;
    }
    const int st = esp_http_client_get_status_code(c);
    if (st != 200) {
        ESP_LOGW(TAG, "%s -> HTTP %d: %.100s", path, st, O.resp);
        snprintf(O.detail, sizeof(O.detail), "SERVER SAID %d %.24s", st, O.resp);
        for (char *q = O.detail; *q; q++) {
            if ((unsigned char)*q < 32) {   /* first line only */
                *q = 0;
                break;
            }
            if (*q >= 'a' && *q <= 'z') {
                *q -= 32;
            }
        }
    }
    return st;
}

/* ---------- the sync ---------- */

static bool pow_find(uint32_t t, uint32_t *nonce_out)
{
    /* SHA256("SDREG|t|nonce") must start with POW_BITS zero bits */
    char buf[48];
    uint8_t d[32];
    const uint32_t start = esp_random();
    for (uint32_t i = 0; i < 20000000u; i++) {
        const uint32_t n = start + i;
        const int len = snprintf(buf, sizeof(buf), "SDREG|%lu|%lu", (unsigned long)t, (unsigned long)n);
        sd_sha256(buf, len, d);
        if (d[0] == 0 && d[1] == 0 && (d[2] >> (24 - POW_BITS)) == 0) {
            *nonce_out = n;
            return true;
        }
        if ((i & 4095) == 0) {
            if (O.cancel) {
                return false;
            }
            vTaskDelay(1);   /* stay friendly to the other tasks on this core */
        }
    }
    return false;
}

static void add_rec(rec_t *r, const char *perf, const char *tag, const char *cc)
{
    r->perf = strtof(perf, NULL);
    snprintf(r->tag, sizeof(r->tag), "%s", tag);
    for (char *p = r->tag; *p; p++) {
        if (*p == '_') {
            *p = ' ';   /* spaces in names travel as '_' */
        }
    }
    snprintf(r->cc, sizeof(r->cc), "%s", cc);
}

/* Parse the server's reply (line based):
 *   OK <accepted>
 *   E <key> <rules>        then for that event:
 *   W <perf> <tag> <cc>    world top 3
 *   N <cc> <perf> <tag>    best of that nation
 *   R <cc> <perf> <tag> <cc2>  best of the region that cc belongs to */
static bool parse_reply(lb_cache_t *c)
{
    memset(c, 0, sizeof(*c));
    lb_event_t *e = NULL;
    char *save = NULL;
    ghost_downloads_clear();
    for (char *line = strtok_r(O.resp, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char a[16], b[16], d[16], f[16];
        if (line[0] == 'G' && line[1] == ' ') {
            /* G <W|N|R> <ev> <rules> <askcc|-> <tag> <cc> <fin> <data>: a record holder's ghost */
            char kind, gev[12], ask[4], tag[12], cc[4];
            int rules, used = 0;
            float fin;
            if (sscanf(line, "G %c %11s %d %3s %11s %3s %f %n", &kind, gev, &rules, ask, tag, cc, &fin, &used) == 7 && used > 0) {
                ghost_download(kind, gev, rules, ask, tag, cc, fin, line + used);
            }
            continue;
        }
        if (line[0] == 'D' && line[1] == ' ') {
            /* D <day> <ev> <twist> <seconds to the next one>: today's challenge */
            unsigned long day;
            char dev[12], tw[12];
            if (sscanf(line, "D %lu %11s %11s", &day, dev, tw) == 3) {
                c->daily.day = (uint32_t)day;
                snprintf(c->daily.ev, sizeof(c->daily.ev), "%.7s", dev);
                c->daily.twist = !strcmp(tw, "TURBO") ? TWIST_TURBO : !strcmp(tw, "MIRROR") ? TWIST_MIRROR : TWIST_NONE;
            }
            continue;
        }
        if (line[0] == 'D' && line[1] == 'T') {
            if (sscanf(line, "DT %15s %15s %15s", a, b, d) == 3 && c->daily.n < 5) {
                add_rec(&c->daily.top[c->daily.n++], a, b, d);
            }
            continue;
        }
        if (line[0] == 'E' && sscanf(line, "E %7s %15s", a, b) == 2 && c->n < EV_COUNT) {
            e = &c->ev[c->n++];
            snprintf(e->key, sizeof(e->key), "%.7s", a);
            e->rules = (uint8_t)atoi(b);
        } else if (!e) {
            continue;
        } else if (line[0] == 'W' && sscanf(line, "W %15s %15s %15s", a, b, d) == 3 && e->nw < 3) {
            add_rec(&e->world[e->nw++], a, b, d);
        } else if (line[0] == 'N' && sscanf(line, "N %15s %15s %15s", a, b, d) == 3 && e->nn < PLAYER_MAX) {
            add_rec(&e->nation[e->nn++], b, d, a);
        } else if (line[0] == 'R' && sscanf(line, "R %15s %15s %15s %15s", a, b, d, f) == 4 && e->nr < PLAYER_MAX) {
            add_rec(&e->region[e->nr], b, d, f);
            /* remember which region by storing the asking cc in the spare byte of the tag? keep it simple:
             * region records are matched by region of rec.cc */
            e->nr++;
        }
    }
    c->magic = LB_MAGIC;
    return strncmp(O.resp, "OK", 2) == 0 || c->n > 0;
}

/* everyone's countries on this board, e.g. "se de" */
static void my_countries(char *out, size_t n)
{
    out[0] = 0;
    for (int i = 0; i < PLAYER_MAX; i++) {
        const player_t *p = player_get(i);
        if (p && p->name[0] && p->country < g_country_count) {
            const char *cc = g_countries[p->country].code;
            if (!strstr(out, cc)) {
                strncat(out, cc, n - strlen(out) - 1);
                strncat(out, " ", n - strlen(out) - 1);
            }
        }
    }
}

static bool do_sync(void)
{
    bool ok = false;
    lb_cache_t *fresh = heap_caps_calloc(1, sizeof(lb_cache_t), MALLOC_CAP_SPIRAM);
    char *body = heap_caps_malloc(BODY_MAX, MALLOC_CAP_SPIRAM);
    O.resp = heap_caps_malloc(RESP_MAX, MALLOC_CAP_SPIRAM);
    if (!fresh || !body || !O.resp) {
        O.msg = "OUT OF MEMORY";
        goto out;
    }
    esp_http_client_config_t cfg = {
        .url = O.api,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .keep_alive_enable = true,
        .event_handler = on_http,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
        .user_agent = "StickmanDecathlon (ESP32-S31)",   /* a named client gets past bot filters */
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        O.msg = "HTTP INIT FAILED";
        goto out;
    }

    /* 1. server time (signatures carry it; the board has no clock) */
    O.msg = "TALKING TO SERVER...";
    O.prog = 0.4f;
    uint32_t now = 0;
    int st0 = http(c, HTTP_METHOD_GET, "/v1/time", NULL, NULL);
    if (st0 == 0 && !O.cancel) {
        vTaskDelay(pdMS_TO_TICKS(1500));   /* a fresh link sometimes needs a moment (DHCP DNS, captive ARP) */
        O.detail[0] = 0;
        st0 = http(c, HTTP_METHOD_GET, "/v1/time", NULL, NULL);
    }
    if (st0 != 200 || sscanf(O.resp, "T %lu", (unsigned long *)&now) != 1) {
        O.msg = "SERVER NOT REACHABLE";
        goto close;
    }

    /* 2. first sync from this board: register (proof of work, ~1 s) */
    if (!O.dev_id[0] || !O.dev_key[0]) {
        O.msg = "REGISTERING BOARD...";
        O.prog = 0.5f;
        uint32_t nonce;
        if (!pow_find(now, &nonce)) {
            O.msg = O.cancel ? "CANCELLED" : "REGISTER FAILED";
            goto close;
        }
        snprintf(body, BODY_MAX, "T %lu\nP %lu\n", (unsigned long)now, (unsigned long)nonce);
        char id[40] = {0}, key[72] = {0};
        if (http(c, HTTP_METHOD_POST, "/v1/register", body, NULL) != 200 ||
                sscanf(O.resp, "ID %39s KEY %71s", id, key) != 2 || strlen(id) != 32 || strlen(key) != 64) {
            O.msg = "REGISTER REFUSED";
            goto close;
        }
        snprintf(O.dev_id, sizeof(O.dev_id), "%s", id);
        snprintf(O.dev_key, sizeof(O.dev_key), "%s", key);
        save_net();
    }
    if (O.cancel) {
        O.msg = "CANCELLED";
        goto close;
    }

    /* 3. upload: every local record (best per athlete), signed */
    O.msg = "SENDING RECORDS...";
    O.prog = 0.65f;
    char ccs[48];
    my_countries(ccs, sizeof(ccs));
    int len = snprintf(body, BODY_MAX, "T %lu\nFW %s\nC %s\n", (unsigned long)now, esp_app_get_description()->version, ccs);
    for (int ev = 0; ev < EV_COUNT && len < 3900; ev++) {
        const event_def_t *d = g_events[ev];
        const score_table_t *t = scores_get(ev);
        if (!d || !d->key) {
            continue;
        }
        for (int i = 0; i < t->n && len < 3900; i++) {
            const score_entry_t *e = &t->e[i];
            if (e->country >= g_country_count || e->perf < 0.0f) {
                continue;
            }
            bool dup = false;   /* the table is sorted: only each athlete's best */
            for (int j = 0; j < i; j++) {
                dup |= !strcmp(t->e[j].name, e->name) && t->e[j].country == e->country;
            }
            if (dup) {
                continue;
            }
            char tag[SCORE_NAME_LEN];
            snprintf(tag, sizeof(tag), "%s", e->name);
            for (char *p = tag; *p; p++) {
                if (*p == ' ') {
                    *p = '_';
                }
            }
            len += snprintf(body + len, BODY_MAX - len, "S %s %d %s %s %.3f\n", d->key, d->rules, tag,
                            g_countries[e->country].code, e->perf);
        }
    }
    /* full decathlon totals: each athlete's best total (points) */
    {
        const score_table_t *t = scores_get(EV_COUNT);
        for (int i = 0; i < t->n && len < 3900; i++) {
            const score_entry_t *e = &t->e[i];
            bool dup = false;
            for (int j = 0; j < i; j++) {
                dup |= !strcmp(t->e[j].name, e->name) && t->e[j].country == e->country;
            }
            if (dup || e->country >= g_country_count || e->pts <= 0) {
                continue;
            }
            char tag[SCORE_NAME_LEN];
            snprintf(tag, sizeof(tag), "%s", e->name);
            for (char *p = tag; *p; p++) {
                if (*p == ' ') {
                    *p = '_';
                }
            }
            len += snprintf(body + len, BODY_MAX - len, "S deca %d %s %s %ld\n", DECA_RULES, tag,
                            g_countries[e->country].code, (long)e->pts);
        }
    }
    /* athlete profiles for the website: trophies, gear, dance, daily streak */
    for (int i = 0; i < PLAYER_MAX && len < BODY_MAX - 96; i++) {
        const player_t *p = player_get(i);
        if (!p || !p->name[0] || p->country >= g_country_count) {
            continue;
        }
        char tag[PLAYER_NAME_LEN + 1];
        snprintf(tag, sizeof(tag), "%s", p->name);
        for (char *c = tag; *c; c++) {
            if (*c == ' ') {
                *c = '_';
            }
        }
        len += snprintf(body + len, BODY_MAX - len, "A %s %s %lx %u %d %d\n", tag, g_countries[p->country].code,
                        (unsigned long)trophy_bits(i), (unsigned)gear_worn(i), dance_of(i), daily_streak());
    }
    /* today's daily challenge results */
    if (O.cache_ok && O.cache->daily.day) {
        for (int i = 0; i < EV_COUNT; i++) {
            if (g_events[i] && g_events[i]->key && !strcmp(g_events[i]->key, O.cache->daily.ev)) {
                len += daily_upload_lines(body + len, BODY_MAX - len - 1, O.cache->daily.ev, g_events[i]->rules);
            }
        }
    }
    /* PB ghosts that haven't been uploaded yet */
    len += ghost_upload_lines(body + len, BODY_MAX - len - 1);
    uint8_t key[32], mac[32];
    for (int i = 0; i < 32; i++) {
        unsigned v;
        sscanf(O.dev_key + 2 * i, "%2x", &v);
        key[i] = (uint8_t)v;
    }
    sd_hmac_sha256(key, 32, body, len, mac);
    char sig[65];
    sd_hex32(mac, sig);
    const int st = http(c, HTTP_METHOD_POST, "/v1/sync", body, sig);
    if (st != 200) {
        ESP_LOGW(TAG, "sync status %d: %.120s", st, O.resp);
        O.msg = st == 429 ? "TOO SOON - TRY IN A MINUTE" : st == 401 ? "BOARD NOT RECOGNISED" : "SYNC REFUSED";
        if (st == 401) {
            O.dev_id[0] = O.dev_key[0] = 0;   /* register again next time */
            save_net();
        }
        goto close;
    }

    ghost_upload_done();   /* the server has them now */

    /* 4. save the fresh records */
    O.msg = "SAVING RECORDS...";
    O.prog = 0.9f;
    if (!parse_reply(fresh)) {
        O.msg = "BAD REPLY";
        goto close;
    }
    fresh->fetched = now;
    if (!save_cache(fresh)) {
        O.msg = "COULD NOT SAVE";
        goto close;
    }
    memcpy(O.cache, fresh, sizeof(*fresh));
    O.cache_ok = true;
    daily_set_day(fresh->daily.day);
    O.last_sync = now;
    save_net();
    O.msg = "SYNCED!";
    ok = true;

close:
    esp_http_client_cleanup(c);
out:
    heap_caps_free(fresh);
    heap_caps_free(body);
    heap_caps_free(O.resp);
    O.resp = NULL;
    return ok;
}

/* ---------- firmware updates (over the air) ---------- */

/* "1.10.2" vs "1.9.7": <0, 0, >0 */
static int ver_cmp(const char *a, const char *b)
{
    for (int i = 0; i < 3; i++) {
        const long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) {
            return x < y ? -1 : 1;
        }
        a += *a == '.';
        b += *b == '.';
    }
    return 0;
}

/* Ask the website which firmware is current. Silent: a failed check changes nothing. */
static void check_update(void)
{
    O.resp = heap_caps_malloc(RESP_MAX, MALLOC_CAP_SPIRAM);
    if (!O.resp) {
        return;
    }
    O.resp_len = 0;
    O.resp[0] = 0;
    esp_http_client_config_t cfg = {
        .url = UPDATE_BASE "version.json",
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .event_handler = on_http,
        .buffer_size = 2048,
        .user_agent = "StickmanDecathlon (ESP32-S31)",
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (c && esp_http_client_perform(c) == ESP_OK && esp_http_client_get_status_code(c) == 200) {
        /* {"version": "1.2.0", "app_bytes": 2217456, ...}: tiny, no JSON parser needed */
        char ver[16] = "";
        unsigned long bytes = 0;
        const char *v = strstr(O.resp, "\"version\"");
        const char *b = strstr(O.resp, "\"app_bytes\"");
        if (v && b && sscanf(strchr(v, ':') + 1, " \"%15[0-9.]\"", ver) == 1 && sscanf(strchr(b, ':') + 1, " %lu", &bytes) == 1) {
            const char *mine = esp_app_get_description()->version;
            const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
            const bool newer = ver_cmp(ver, mine) > 0 && next && bytes > 0 && bytes <= next->size;
            ESP_LOGI(TAG, "website firmware %s (%lu bytes), running %s%s", ver, bytes, mine, newer ? ": UPDATE AVAILABLE" : "");
            snprintf(O.upd_ver, sizeof(O.upd_ver), "%s", newer ? ver : "");
            O.upd_bytes = newer ? (uint32_t)bytes : 0;
            save_net();
        }
    } else {
        ESP_LOGW(TAG, "update check failed");
    }
    if (c) {
        esp_http_client_cleanup(c);
    }
    heap_caps_free(O.resp);
    O.resp = NULL;
}

/* Download the new app into the spare slot, verify it, switch to it. The running
 * game is never touched: a failed or cancelled download just leaves it as it was. */
static bool do_update(void)
{
    esp_http_client_config_t http = {
        .url = UPDATE_BASE "stickman-decathlon.bin",
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 20000,
        .buffer_size = 4096,
        .buffer_size_tx = 1024,
        .keep_alive_enable = true,
        .user_agent = "StickmanDecathlon (ESP32-S31)",
    };
    esp_https_ota_config_t oc = {.http_config = &http};
    esp_https_ota_handle_t h = NULL;
    O.msg = "DOWNLOADING...";
    O.prog = 0.4f;
    esp_err_t e = esp_https_ota_begin(&oc, &h);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "ota begin: %s", esp_err_to_name(e));
        O.msg = "UPDATE SERVER NOT REACHABLE";
        snprintf(O.detail, sizeof(O.detail), "%.40s", esp_err_to_name(e));
        return false;
    }
    /* is it really our game? (never install some other project's image) */
    esp_app_desc_t nd;
    if (esp_https_ota_get_img_desc(h, &nd) != ESP_OK ||
            strcmp(nd.project_name, esp_app_get_description()->project_name)) {
        ESP_LOGE(TAG, "ota: not our firmware ('%s')", nd.project_name);
        O.msg = "THAT'S NOT OUR FIRMWARE";
        esp_https_ota_abort(h);
        return false;
    }
    ESP_LOGI(TAG, "ota: downloading %s", nd.version);
    const int total = esp_https_ota_get_image_size(h);
    while ((e = esp_https_ota_perform(h)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        if (O.cancel) {
            esp_https_ota_abort(h);
            O.msg = "CANCELLED";
            return false;
        }
        const int got = esp_https_ota_get_image_len_read(h);
        const int all = total > 0 ? total : (int)O.upd_bytes;
        if (all > 0) {
            O.prog = 0.4f + 0.55f * (float)got / (float)all;
        }
    }
    if (e != ESP_OK || !esp_https_ota_is_complete_data_received(h)) {
        ESP_LOGE(TAG, "ota download: %s", esp_err_to_name(e));
        O.msg = "DOWNLOAD FAILED";
        snprintf(O.detail, sizeof(O.detail), "%.40s", esp_err_to_name(e));
        esp_https_ota_abort(h);
        return false;
    }
    O.msg = "CHECKING...";
    e = esp_https_ota_finish(h);   /* verifies the image, then makes it the boot app */
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "ota finish: %s", esp_err_to_name(e));
        O.msg = e == ESP_ERR_OTA_VALIDATE_FAILED ? "DOWNLOAD DAMAGED" : "UPDATE FAILED";
        snprintf(O.detail, sizeof(O.detail), "%.40s", esp_err_to_name(e));
        return false;
    }
    ESP_LOGI(TAG, "ota: %s installed, restarting", nd.version);
    O.upd_ver[0] = 0;
    O.upd_bytes = 0;
    save_net();
    O.msg = "UPDATED! RESTARTING...";
    O.prog = 1.0f;
    return true;
}

bool online_daily(online_daily_t *out)
{
    if (!O.cache_ok || !O.cache->daily.day) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->ev = -1;
    for (int i = 0; i < EV_COUNT; i++) {
        if (g_events[i] && g_events[i]->key && !strcmp(g_events[i]->key, O.cache->daily.ev)) {
            out->ev = i;
        }
    }
    if (out->ev < 0) {
        return false;   /* an event this firmware doesn't have */
    }
    out->day = O.cache->daily.day;
    out->twist = O.cache->daily.twist;
    out->n = O.cache->daily.n;
    for (int i = 0; i < out->n; i++) {
        out->top[i].perf = O.cache->daily.top[i].perf;
        snprintf(out->top[i].tag, sizeof(out->top[i].tag), "%s", O.cache->daily.top[i].tag);
        snprintf(out->top[i].cc, sizeof(out->top[i].cc), "%s", O.cache->daily.top[i].cc);
    }
    return true;
}

bool online_update_available(void) { return O.upd_ver[0] != 0; }
const char *online_update_version(void) { return O.upd_ver; }

/* Called once the game has run fine for a few seconds: a freshly installed
 * update is kept. (Until then, a crash at start rolls back to the old one.) */
void online_mark_good(void)
{
    esp_ota_img_states_t st;
    const esp_partition_t *run = esp_ota_get_running_partition();
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "new firmware %s confirmed", esp_app_get_description()->version);
    }
}

/* ---------- the job task ---------- */

static void job(void *arg)
{
    bool ok = false;
    O.prog = 0.05f;
    if (!wifi_up()) {
        O.msg = "WI-FI START FAILED";
    } else if (!O.job_sync) {
        O.msg = "SCANNING...";
        wifi_scan_config_t sc = {0};
        if (esp_wifi_scan_start(&sc, true) == ESP_OK) {
            uint16_t n = 20;
            wifi_ap_record_t *rec = heap_caps_calloc(n, sizeof(wifi_ap_record_t), MALLOC_CAP_SPIRAM);
            if (rec && esp_wifi_scan_get_ap_records(&n, rec) == ESP_OK) {
                int k = 0;
                for (int i = 0; i < n && k < 12; i++) {   /* strongest first, no duplicates */
                    if (!rec[i].ssid[0]) {
                        continue;
                    }
                    bool dup = false;
                    for (int j = 0; j < k; j++) {
                        dup |= !strcmp(O.aps[j].ssid, (const char *)rec[i].ssid);
                    }
                    if (!dup) {
                        snprintf(O.aps[k].ssid, sizeof(O.aps[k].ssid), "%s", (const char *)rec[i].ssid);
                        O.aps[k].rssi = rec[i].rssi;
                        O.aps[k].open = rec[i].authmode == WIFI_AUTH_OPEN;
                        k++;
                    }
                }
                O.naps = k;
                ok = k > 0;
                O.msg = ok ? "PICK YOUR NETWORK" : "NO WI-FI FOUND";
            } else {
                O.msg = "SCAN FAILED";
            }
            heap_caps_free(rec);
        } else {
            O.msg = "SCAN FAILED";
        }
    } else {
        O.msg = "CONNECTING...";
        if (!wifi_connect()) {
            O.msg = O.cancel ? "CANCELLED" : "COULD NOT CONNECT";
            const uint8_t r = O.disc_reason;
            if (!O.cancel) {
                snprintf(O.detail, sizeof(O.detail), "%s (REASON %u)",
                         r == WIFI_REASON_NO_AP_FOUND ? "NETWORK NOT FOUND"
                         : (r == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT || r == WIFI_REASON_HANDSHAKE_TIMEOUT ||
                            r == WIFI_REASON_AUTH_FAIL || r == WIFI_REASON_MIC_FAILURE ||
                            r == WIFI_REASON_CONNECTION_FAIL) ? "WRONG PASSWORD?"
                         : r == WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY ? "ROUTER SECURITY NOT SUPPORTED"
                         : r == WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD ? "ROUTER SECURITY TOO OLD"
                         : r == WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD ? "SIGNAL TOO WEAK"
                         : r == 0 ? "NO IP ADDRESS (DHCP)" : "WI-FI REFUSED", r);
            }
        } else if (O.job_update) {
            ok = do_update();
        } else {
            ok = do_sync();
            if (!O.cancel) {
                check_update();   /* Wi-Fi is on anyway: is there newer firmware? */
            }
        }
    }
    wifi_down();
    O.prog = 1.0f;
    O.st = ok ? ON_OK : ON_FAIL;
    ESP_LOGI(TAG, "%s %s: %s %s", O.job_update ? "update" : O.job_sync ? "sync" : "scan", ok ? "ok" : "failed",
             online_msg(), O.detail);
    if (ok && O.job_update) {
        vTaskDelay(pdMS_TO_TICKS(1800));   /* let "UPDATED!" show */
        esp_restart();
    }
    vTaskDelete(NULL);
}

static void start_job(bool sync, bool update)
{
    if (O.st == ON_BUSY) {
        return;
    }
    O.job_sync = sync;
    O.job_update = update;
    O.cancel = false;
    O.st = ON_BUSY;
    O.prog = 0.0f;
    O.msg = sync ? "STARTING WI-FI..." : "SCANNING...";
    O.detail[0] = 0;
    /* core 0: the IMU task owns core 1 */
    if (xTaskCreatePinnedToCore(job, "online", TASK_STACK, NULL, 3, NULL, 0) != pdPASS) {
        O.st = ON_FAIL;
        O.msg = "NO MEMORY FOR TASK";
    }
}

void online_scan(void)
{
    O.naps = 0;
    start_job(false, false);
}

void online_sync(void)
{
    if (!online_server_configured()) {
        O.st = ON_FAIL;
        O.msg = "SERVER NOT SET UP YET";
        return;
    }
    if (!O.ssid[0]) {
        O.st = ON_FAIL;
        O.msg = "SET UP WI-FI FIRST";
        return;
    }
    start_job(true, false);
}

void online_update(void)
{
    if (!O.upd_ver[0] || !O.ssid[0] || O.st == ON_BUSY) {
        return;
    }
    start_job(true, true);
}

/* ---------- records for opponents ---------- */

static const lb_event_t *cached(const event_def_t *ev)
{
    if (!O.cache_ok || !ev || !ev->key) {
        return NULL;
    }
    for (int i = 0; i < O.cache->n; i++) {
        const lb_event_t *e = &O.cache->ev[i];
        if (!strcmp(e->key, ev->key) && e->rules == ev->rules) {
            return e;
        }
    }
    return NULL;
}

float online_record(const event_def_t *ev, opp_mode_t mode, const char *cc, char *who, int who_len)
{
    const lb_event_t *e = cached(ev);
    const rec_t *r = NULL;
    if (!e) {
        return -1.0f;
    }
    if (mode == OPP_WORLD && e->nw > 0) {
        r = &e->world[0];
    } else if (mode == OPP_NATION && cc) {
        for (int i = 0; i < e->nn; i++) {
            if (!strcmp(e->nation[i].cc, cc)) {
                r = &e->nation[i];
            }
        }
    } else if (mode == OPP_REGION && cc) {
        const char *reg = online_region_of(cc);
        for (int i = 0; reg && i < e->nr; i++) {
            const char *rr = online_region_of(e->region[i].cc);
            if (rr && !strcmp(rr, reg)) {
                r = &e->region[i];
            }
        }
    }
    if (!r) {
        return -1.0f;
    }
    if (who) {
        snprintf(who, who_len, "%s %s", r->tag, r->cc);
    }
    return r->perf;
}
