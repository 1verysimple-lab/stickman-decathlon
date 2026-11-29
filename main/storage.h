#pragma once

#include <stdbool.h>
#include <stdint.h>

#define GHOST_MAX_SAMPLES 160   /* 0.5 s per sample -> covers up to 80 s */
#define GHOST_DT          0.5f

typedef struct {
    int32_t best_level;         /* highest unlocked sprint level (>=1) */
    uint32_t best_sprint_ms;    /* personal best 200 m sprint time in ms (0 = none) */
    uint32_t best_slalom_ms;    /* personal best 200 m slalom time in ms (0 = none) */
    uint32_t best_endless_m;    /* best distance in endless river (metres) */
    bool haptics_on;
    bool audio_on;
    uint16_t ghost_len;                         /* valid samples in ghost_dm */
    uint16_t ghost_dm[GHOST_MAX_SAMPLES];       /* distance in decimetres every 0.5 s */
} save_data_t;

/** Initialize NVS and load saved progress + ghost replay. */
void storage_init(save_data_t *out);

/** Persist current records and preferences to NVS. */
void storage_save(const save_data_t *data);

/** Sample the stored ghost distance (metres) at race time `t` seconds. */
float storage_ghost_dist(const save_data_t *data, float t);
