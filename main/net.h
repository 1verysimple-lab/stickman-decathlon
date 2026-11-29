#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool connected;      /* heard from a peer within the last 3 s */
    bool peer_ready;     /* peer has rowed to ready in lobby */
    bool race_start;     /* synchronized start signal received */
    bool is_host;        /* deterministic host tie-break via MAC */
    float d;             /* peer distance (metres) */
    float v;             /* peer velocity (m/s) */
    float paddle;        /* peer paddle lean (-1..1) */
    float yaw;           /* peer hull yaw (rad) */
    float fin;           /* peer finish time (<0 if still racing) */
    int rssi;            /* signal strength for lobby display */
} net_peer_t;

/** Lazily bring up Wi-Fi STA + ESP-NOW broadcast on channel 1. Returns true on success. */
bool net_start(void);

/** Tear down ESP-NOW + Wi-Fi to save power when returning to solo modes. */
void net_stop(void);

bool net_active(void);

/** Broadcast lobby beacon (whether we are ready, and if host is triggering countdown). */
void net_send_lobby(bool ready, bool start_go);

/** Broadcast live race telemetry (~20 Hz). */
void net_send_state(float d, float v, float paddle, float yaw, float fin);

/** Reset peer race flags between heats while keeping discovery alive. */
void net_reset_race(void);

/** Snapshot latest peer state. */
void net_get_peer(net_peer_t *out);
