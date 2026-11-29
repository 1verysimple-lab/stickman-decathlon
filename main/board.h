#pragma once

#include <stdbool.h>
#include "esp_err.h"

#define LCD_W 480
#define LCD_H 480

/** Power the display rail, detect board revision, bring up display, IMU, motor and buttons. */
esp_err_t board_init(void);

/** Board revision: 10 for v1.0, 12 for v1.1/v1.2. */
int board_revision(void);

/** Send rows [y0, y1) of RGB565 (byte-swapped) pixels, full width. Returns once the
 *  previous transfer has finished, so callers can double-buffer. */
void board_lcd_draw(int y0, int y1, const void *pixels);

bool board_imu_ok(void);

/** Latest acceleration in g. Returns false if the IMU is unavailable. */
bool board_imu_read(float *ax, float *ay, float *az);

/** Latest acceleration (g) and gyroscope angular rate (deg/s). Any output pointer may be NULL. */
bool board_imu_read_all(float *ax, float *ay, float *az, float *gx, float *gy, float *gz);

/** Pulse the vibration motor at full strength for `ms` milliseconds (non-blocking). */
void board_vibrate(int ms);

/** Paddle-pull haptic: fast surge to `strength` (0..1), then a slow fade over `ms`
 *  with a light water-drag texture. Long + strong for heavy pulls, short for quick ones. */
void board_haptic_pull(int ms, float strength);

/** Textured water/impact rumble haptic for rapids, hydro-surge, and obstacle hits. */
void board_haptic_rumble(int ms, float strength);

/** True once per press of either the AI button or the BOOT button. */
bool board_button_pressed(void);

/** True while either button is held down. */
bool board_button_down(void);

/** Individual button states and rising-edge presses. */
bool board_btn_ai_down(void);
bool board_btn_ai_pressed(void);
bool board_btn_boot_down(void);
bool board_btn_boot_pressed(void);

/** Touch screen: true while a finger is down, with screen coordinates (0..479). */
bool board_touch_read(int *x, int *y);
bool board_touch_ok(void);

/** Turn all vibration on/off. */
void board_haptics_enable(bool on);
bool board_haptics_enabled(void);
