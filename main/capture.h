/*
 * USB screenshots: the PC (tools/screenshot.py) sends 'S' over the USB serial
 * port, the next frame is copied strip by strip into PSRAM, and a background
 * task sends it back RLE-packed. The game keeps running while it's sent.
 */
#pragma once

#include <stdint.h>

/** Allocates the PSRAM frame and starts the listener task. */
void capture_init(void);

/** gfx_present(): returns the PSRAM frame to copy this frame into, or NULL. */
uint16_t *capture_frame_begin(void);

/** gfx_present(): the whole frame has been copied. */
void capture_frame_done(void);
