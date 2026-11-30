#pragma once

/* Kayak Sprint (decathlon event 10). The event itself is ev_kayak in event.h. */

/** Load the kayak save + buzz/sound preferences. Call once at boot. */
void kayak_init(void);

/** CPU rival level 1..10 for the kayak sprint. */
int kayak_get_level(void);
/** Off in single events, where the AI button pauses instead. */
void kayak_set_ai_button(bool on);
void kayak_set_level(int lv);

/** Persist the current buzz / sound settings. */
void kayak_save_prefs(void);
