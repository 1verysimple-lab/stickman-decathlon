/*
 * USB screenshots (see capture.h).
 *
 * Protocol on the USB serial port (the game's console port):
 *   PC -> board   'P'                         ping
 *   board -> PC   "@PONG stickman <version>\n"
 *   PC -> board   'S'                         screenshot of the next frame
 *   board -> PC   "\n@SHOT <w> <h> <len> <crc32>\n" <len bytes> "\n@END\n"
 * The bytes are runs of [count 1..255][pixel hi][pixel lo] (byte-swapped RGB565,
 * as it sits in the frame buffer). crc32 is zlib's, over those bytes.
 * Log output is muted while a picture is on the wire so it can't mix in.
 */

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "tinyusb_cdc_acm.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "board.h"
#include "capture.h"

static const char *TAG = "capture";

#define FRAME_PX (LCD_W * LCD_H)
#define PACK_MAX (FRAME_PX * 3)

static uint16_t *s_frame;        /* PSRAM: one full frame */
static uint8_t *s_pack;          /* PSRAM: RLE-packed frame */
static volatile bool s_want;     /* the PC asked: grab the next frame */
static volatile bool s_busy;     /* a frame is being copied this present */
static SemaphoreHandle_t s_done;

uint16_t *capture_frame_begin(void)
{
    if (!s_want || !s_frame) {
        return NULL;
    }
    s_want = false;
    s_busy = true;
    return s_frame;
}

void capture_frame_done(void)
{
    if (s_busy) {
        s_busy = false;
        xSemaphoreGive(s_done);
    }
}

/* Raw on the TinyUSB CDC port that is the game's console (COM port on the PC):
 * no line-ending translation, which would wreck the binary picture. */
#define ITF TINYUSB_CDC_ACM_0

static void send_all(const void *data, size_t len)
{
    const uint8_t *p = data;
    int stalls = 0;
    while (len > 0) {
        const size_t q = tinyusb_cdcacm_write_queue(ITF, p, len);
        p += q;
        len -= q;
        if (q == 0) {
            if (tinyusb_cdcacm_write_flush(ITF, pdMS_TO_TICKS(100)) != ESP_OK && ++stalls > 30) {
                return;          /* nobody reading for ~3 s: give up */
            }
        } else {
            stalls = 0;
        }
    }
    tinyusb_cdcacm_write_flush(ITF, pdMS_TO_TICKS(100));
}

static int read_byte(void)
{
    for (;;) {
        uint8_t c;
        size_t n = 0;
        if (tinyusb_cdcacm_initialized(ITF) && tinyusb_cdcacm_read(ITF, &c, 1, &n) == ESP_OK && n == 1) {
            return c;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static size_t pack(void)
{
    size_t o = 0;
    for (int i = 0; i < FRAME_PX;) {
        const uint16_t px = s_frame[i];
        int run = 1;
        while (run < 255 && i + run < FRAME_PX && s_frame[i + run] == px) {
            run++;
        }
        const uint8_t *b = (const uint8_t *)&s_frame[i];
        s_pack[o++] = (uint8_t)run;
        s_pack[o++] = b[0];
        s_pack[o++] = b[1];
        i += run;
    }
    return o;
}

static void send_line(const char *s)
{
    send_all(s, strlen(s));
}

static void capture_task(void *arg)
{
    char line[96];
    for (;;) {
        const int c = read_byte();
        if (c == 'P') {
            snprintf(line, sizeof(line), "\n@PONG stickman %s\n", esp_app_get_description()->version);
            send_line(line);
        } else if (c == 'S') {
            xSemaphoreTake(s_done, 0);   /* drop any stale signal */
            s_want = true;
            if (xSemaphoreTake(s_done, pdMS_TO_TICKS(2000)) != pdTRUE) {
                s_want = false;
                send_line("\n@ERR no frame\n");
                continue;
            }
            const size_t len = pack();
            const uint32_t crc = esp_rom_crc32_le(0, s_pack, len);
            esp_log_level_set("*", ESP_LOG_NONE);
            snprintf(line, sizeof(line), "\n@SHOT %d %d %u %lu\n", LCD_W, LCD_H, (unsigned)len, (unsigned long)crc);
            send_line(line);
            send_all(s_pack, len);
            send_line("\n@END\n");
            esp_log_level_set("*", (esp_log_level_t)CONFIG_LOG_DEFAULT_LEVEL);
        }
    }
}

void capture_init(void)
{
    s_frame = heap_caps_malloc(FRAME_PX * 2, MALLOC_CAP_SPIRAM);
    s_pack = heap_caps_malloc(PACK_MAX, MALLOC_CAP_SPIRAM);
    s_done = xSemaphoreCreateBinary();
    if (!s_frame || !s_pack || !s_done) {
        ESP_LOGW(TAG, "no memory for screenshots");
        return;
    }
    xTaskCreate(capture_task, "capture", 3072, NULL, 2, NULL);
    ESP_LOGI(TAG, "USB screenshots ready");
}
