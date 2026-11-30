#pragma once

#include <stdbool.h>

/* The menu theme. Call music_update() every frame: want = on a menu screen. */
void music_update(bool want);
void music_enable(bool on);
bool music_enabled(void);
/** An anthem is about to play: the theme no longer owns the tune player. */
void music_release(void);
bool music_playing(void);
