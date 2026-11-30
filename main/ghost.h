#pragma once

/*
 * Ghost racing for the four races (100 m, cycling, swim, kayak).
 *
 * Every race records the player's distance every GH_DT seconds. A new best
 * becomes that athlete's PB ghost. Syncs upload PB ghosts and bring back the
 * record holders' ghosts (world / nation / region). Before a race the app
 * picks the ghost that matches the chosen opponent; the race then lets one
 * rival replay it exactly (drawn see-through, with its label).
 *
 * Stored in the "lb" NVS partition: PB ghosts in namespace "gh"
 * ("p<ev>_<slot>"), downloaded ones in "ghd" ("w<ev>", "n<ev><cc>", "r<ev><cc>").
 */

#include <stdbool.h>
#include <stdint.h>
#include "online.h"
#include "gfx.h"

#define GH_DT  0.2f    /* seconds per sample */
#define GH_MAX 750     /* 150 s */

typedef struct {
    uint16_t n;            /* samples: distance at k * GH_DT */
    uint8_t sent;          /* PB ghosts: already uploaded */
    uint8_t rules;         /* the event's rules version when recorded */
    float fin;             /* finish time, s */
    char tag[9];
    char cc[3];
    uint16_t dm[GH_MAX];   /* distance in decimetres (blob stores only n of these) */
} ghost_t;

void ghost_init(void);
bool ghost_is_race(int ev);

/* --- recording (the race calls ghost_rec every frame while it runs) --- */
void ghost_rec_begin(void);
void ghost_rec(float race_t, float dist_m);
/** The race is over: keep the run as `slot`'s PB ghost if it's their best. */
void ghost_finish(int ev, int slot, float fin, const char *tag, const char *cc);

/** An athlete was deleted: drop their PB ghosts. */
void ghost_forget_slot(int slot);

/* --- racing one --- */
/** Pick the ghost for the coming race (none if there isn't one). */
void ghost_select(int ev, opp_mode_t mode, int slot, const char *tag, const char *cc);
/** The ghost to race, or NULL. */
const ghost_t *ghost_active(void);
/** Its distance (m) at race time t (coasts to a stop after its finish). */
float ghost_dist(const ghost_t *g, float t);
/** Short label to draw over it: "YOUR PB", "WR ANNA", ... */
const char *ghost_label(void);
/** Pale colour every race uses for the ghost. */
#define GHOST_COL RGB(170, 225, 255)

/* --- online (called from online.c) --- */
/** Append "G <key> <rules> <tag> <cc> <fin> <data>" lines for PB ghosts not uploaded yet. */
int ghost_upload_lines(char *buf, int room);
/** The sync went through: mark those as uploaded. */
void ghost_upload_done(void);
/** A sync reply is coming: forget the old downloaded ghosts. */
void ghost_downloads_clear(void);
/** One "G" line from the reply: kind 'W' / 'N' / 'R'. */
void ghost_download(char kind, const char *evkey, int rules, const char *askcc, const char *tag, const char *cc,
                    float fin, const char *data);
