#pragma once

/*
 * Online leaderboard, offline-first.
 *
 * Wi-Fi is OFF during play. The radio is only switched on for a Wi-Fi scan, a sync
 * or a firmware update that the player starts, on a background task, and switched
 * off afterwards (HTTP client and TLS buffers freed; the driver stays set up).
 * The game loop keeps running; the UI polls online_state() / online_msg().
 *
 * A sync: get the server time -> register this board once (small proof of
 * work, gets a random id + key) -> upload the local records, signed with
 * HMAC-SHA256 -> receive world / nation / region records -> save them to the
 * "lb" NVS partition. A failed sync never touches the local records or the
 * previous cache.
 */

#include <stdbool.h>
#include <stdint.h>
#include "event.h"

typedef enum { ON_IDLE, ON_BUSY, ON_OK, ON_FAIL } online_state_t;

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool open;
} wifi_ap_t;

/* opponents to race against (intro screen picker) */
typedef enum { OPP_PB, OPP_NATION, OPP_REGION, OPP_WORLD, OPP_COUNT } opp_mode_t;

void online_init(void);

online_state_t online_state(void);
/** Short status line for the UI ("CONNECTING...", "NO WI-FI FOUND", ...). */
const char *online_msg(void);
/** Second line after a failure: the exact cause ("WRONG PASSWORD?", "SERVER SAID 403", ...), or "". */
const char *online_detail(void);
/** 0..1 progress of the running job. */
float online_progress(void);
/** Ask the running job to stop (it winds down within ~0.3 s). */
void online_cancel(void);
/** Acknowledge a finished job (state back to IDLE). */
void online_ack(void);

/* Wi-Fi */
void online_scan(void);
int online_scan_count(void);
const wifi_ap_t *online_scan_ap(int i);
void online_set_wifi(const char *ssid, const char *pass);
const char *online_ssid(void);   /* "" = not set up */

/* sync */
void online_sync(void);
bool online_server_configured(void);
/** Unix time of the last good sync, 0 = never. */
uint32_t online_last_sync(void);
const char *online_api(void);

/* cached records (from the last sync) */
bool online_have_cache(void);
/** Record for an event in the given mode. `cc` = your country code (for
 *  nation / region). Returns perf, or -1 if there's none cached (or it's for
 *  another rules version). Fills `who` with "TAG CC" if given. */
float online_record(const event_def_t *ev, opp_mode_t mode, const char *cc, char *who, int who_len);
const char *online_region_of(const char *cc);
const char *online_region_name(const char *cc);

/* daily challenge (from the last sync) */
typedef struct {
    uint32_t day;
    int ev;                   /* event index */
    int twist;                /* twist_t (daily.h) */
    int n;
    struct { float perf; char tag[9]; char cc[3]; } top[5];   /* today's leaders at the last sync */
} online_daily_t;
bool online_daily(online_daily_t *out);

/* firmware updates (checked during every sync, from the website) */
bool online_update_available(void);
/** Newer version on offer, e.g. "1.2.1" ("" = none). */
const char *online_update_version(void);
/** Download + install it in the background, then restart into it. */
void online_update(void);
/** Call once the game runs fine: keeps a freshly installed update (no rollback). */
void online_mark_good(void);
