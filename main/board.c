/*
 * ESP-Mosaico board bring-up: display power, revision detection, CO5300 QSPI
 * AMOLED, BMI270 6-axis IMU (accel + gyro), vibration motor, split buttons.
 *
 * Pin map from Espressif's esp_boards/esp_mosaico board definition:
 *   v1.0: on-board I2C SDA=0  SCL=1,  LCD SCLK=44 RST=42
 *   v1.2: on-board I2C SDA=56 SCL=3,  LCD SCLK=42 RST=44
 */

#include <string.h>
#include <math.h>
#include "board.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_touch_cst9220.h"
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "bmi270_api.h"
#include "audio.h"

static const char *TAG = "board";

#define PIN_VCC_EN    60   /* display / 3V3 rail, active-low */
#define PIN_LCD_CS    50
#define PIN_LCD_D0    36
#define PIN_LCD_D1    51
#define PIN_LCD_D2    35
#define PIN_LCD_D3    9
#define PIN_MOTOR     8
#define PIN_BTN_AI    7
#define PIN_BTN_BOOT  61
#define IMU_ADDR      0x69
#define LCD_MAX_TRANSFER (LCD_W * 48 * 2)

static int s_rev;
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_lcd_io;      /* for brightness changes */
static i2c_master_dev_handle_t s_gauge;         /* BQ27220 fuel gauge (0x55), NULL if absent */
#define GAUGE_ADDR 0x55
static bmi270_handle_t s_imu;
static esp_timer_handle_t s_motor_timer;

/* Driver default sequence, with the column/row window widened to this board's 480x480. */
static const co5300_lcd_init_cmd_t s_lcd_init[] = {
    {0xFE, (uint8_t []){0x00}, 1, 0},
    {0xC4, (uint8_t []){0x80}, 1, 0},
    {0x35, (uint8_t []){0x00}, 0, 10},
    {0x53, (uint8_t []){0x20}, 1, 10},
    {0x51, (uint8_t []){0xFF}, 1, 10},
    {0x63, (uint8_t []){0xFF}, 1, 10},
    {0x2A, (uint8_t []){0x00, 0x00, 0x01, 0xDF}, 4, 0},
    {0x2B, (uint8_t []){0x00, 0x00, 0x01, 0xDF}, 4, 0},
    {0x11, (uint8_t []){0x00}, 0, 60},
    {0x29, (uint8_t []){0x00}, 0, 0},
};

/* Soft-start the active-low rail with a falling PWM duty to limit inrush, then hold it low. */
static void vcc_on(void)
{
    const ledc_timer_config_t tc = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LEDC_TIMER_1,
        .freq_hz = 100000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t cc = {
        .gpio_num = PIN_VCC_EN,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_1,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_1,
        .duty = 255,
        .hpoint = 0,
    };
    if (ledc_timer_config(&tc) == ESP_OK && ledc_channel_config(&cc) == ESP_OK) {
        for (int duty = 255; duty >= 0; duty -= 5) {
            ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, duty);
            ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
            vTaskDelay(pdMS_TO_TICKS(1));
        }
        ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, 0);
        const ledc_channel_config_t deconf = {
            .speed_mode = LEDC_LOW_SPEED_MODE,
            .channel = LEDC_CHANNEL_1,
            .deconfigure = true,
        };
        ledc_channel_config(&deconf);
        ledc_timer_pause(LEDC_LOW_SPEED_MODE, LEDC_TIMER_1);
        const ledc_timer_config_t tdeconf = {
            .speed_mode = LEDC_LOW_SPEED_MODE,
            .timer_num = LEDC_TIMER_1,
            .deconfigure = true,
        };
        ledc_timer_config(&tdeconf);
    } else {
        ESP_LOGW(TAG, "LEDC soft-start unavailable, switching rail on directly");
    }
    gpio_set_level(PIN_VCC_EN, 0);
    const gpio_config_t g = {
        .pin_bit_mask = 1ULL << PIN_VCC_EN,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&g);
    gpio_set_level(PIN_VCC_EN, 0);
    vTaskDelay(pdMS_TO_TICKS(30));
    ESP_LOGI(TAG, "display rail on");
}

static int read_rev_efuse(void)
{
    uint16_t v = 0;
    if (esp_efuse_read_field_blob(ESP_EFUSE_USER_DATA, &v, 16) != ESP_OK) {
        return 0;
    }
    ESP_LOGI(TAG, "eFuse hardware version raw=0x%04x", v);
    if (v == 0x0100) {
        return 10;
    }
    if (v == 0x0101 || v == 0x0102) {
        return 12;
    }
    return 0;
}

static bool probe_imu_bus(int sda, int scl, i2c_master_bus_handle_t *out)
{
    const i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = sda,
        .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus = NULL;
    if (i2c_new_master_bus(&bc, &bus) != ESP_OK) {
        return false;
    }
    if (i2c_master_probe(bus, IMU_ADDR, 50) == ESP_OK) {
        *out = bus;
        return true;
    }
    i2c_del_master_bus(bus);
    return false;
}

static esp_err_t imu_init(i2c_master_bus_handle_t bus)
{
    ESP_RETURN_ON_ERROR(bmi270_sensor_create_from_master_bus_with_address(bus, IMU_ADDR, &s_imu, bmi270_config_file,
                        BMI2_GYRO_CROSS_SENS_ENABLE | BMI2_CRT_RTOSK_ENABLE), TAG, "BMI270 create failed");
    struct bmi2_sens_config cfg[2] = {
        {.type = BMI2_ACCEL},
        {.type = BMI2_GYRO},
    };
    if (bmi2_set_adv_power_save(BMI2_DISABLE, s_imu) != BMI2_OK ||
            bmi2_get_sensor_config(cfg, 2, s_imu) != BMI2_OK) {
        return ESP_FAIL;
    }
    /* 200 Hz, +-8 g, +-2000 dps: fast shakes, punches and spins in the decathlon
     * events exceed the old +-2 g / +-500 dps ranges. */
    cfg[0].cfg.acc.odr = BMI2_ACC_ODR_200HZ;
    cfg[0].cfg.acc.range = BMI2_ACC_RANGE_8G;
    cfg[0].cfg.acc.bwp = BMI2_ACC_NORMAL_AVG4;
    cfg[0].cfg.acc.filter_perf = BMI2_PERF_OPT_MODE;

    cfg[1].cfg.gyr.odr = BMI2_GYR_ODR_200HZ;
    cfg[1].cfg.gyr.range = BMI2_GYR_RANGE_2000;
    cfg[1].cfg.gyr.bwp = BMI2_GYR_NORMAL_MODE;
    cfg[1].cfg.gyr.noise_perf = BMI2_PERF_OPT_MODE;
    cfg[1].cfg.gyr.filter_perf = BMI2_PERF_OPT_MODE;

    if (bmi2_set_sensor_config(cfg, 2, s_imu) != BMI2_OK) {
        return ESP_FAIL;
    }
    const uint8_t sens[] = {BMI2_ACCEL, BMI2_GYRO};
    if (bmi2_sensor_enable(sens, 2, s_imu) != BMI2_OK) {
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "BMI270 ready (accel + gyro)");
    return ESP_OK;
}

static esp_err_t lcd_init(int sclk, int rst)
{
    const spi_bus_config_t bus = CO5300_PANEL_BUS_QSPI_CONFIG(sclk, PIN_LCD_D0, PIN_LCD_D1, PIN_LCD_D2, PIN_LCD_D3,
                                 LCD_MAX_TRANSFER);
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "SPI bus init failed");

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = CO5300_PANEL_IO_QSPI_CONFIG(PIN_LCD_CS, NULL, NULL);
    io_cfg.pclk_hz = 40 * 1000 * 1000;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_cfg, &io), TAG, "panel IO failed");
    s_lcd_io = io;

    const co5300_vendor_config_t vendor = {
        .init_cmds = s_lcd_init,
        .init_cmds_size = sizeof(s_lcd_init) / sizeof(s_lcd_init[0]),
        .flags = {.use_qspi_interface = 1},
    };
    const esp_lcd_panel_dev_config_t pc = {
        .reset_gpio_num = rst,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = (void *)&vendor,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_co5300(io, &pc, &s_panel), TAG, "CO5300 create failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "panel on failed");
    ESP_LOGI(TAG, "CO5300 480x480 ready (SCLK=%d RST=%d)", sclk, rst);
    return ESP_OK;
}

/* ---------- haptics: PWM motor + envelope engine ---------- */

#define MOTOR_TIMER    LEDC_TIMER_2
#define MOTOR_CHANNEL  LEDC_CHANNEL_2
#define MOTOR_DUTY_MAX 1023          /* 10-bit */
#define HAPTIC_TICK_MS 5

typedef enum { ENV_FLAT, ENV_PULL, ENV_RUMBLE, ENV_PATTERN } env_kind_t;
#define PATTERN_MAX 8
static struct {
    env_kind_t kind;
    int64_t t0_us;
    int dur_ms;
    float strength;
    bool active;
    uint16_t seg[PATTERN_MAX];   /* ENV_PATTERN: on, off, on, off ... (ms) */
    int nseg;
} s_env;
static portMUX_TYPE s_env_lock = portMUX_INITIALIZER_UNLOCKED;

static void motor_level(float l)
{
    /* Small ERM motors stall below ~35% duty, so map 0<l<=1 onto 35..100%. */
    uint32_t duty = l > 0.01f ? (uint32_t)((0.35f + 0.65f * fminf(l, 1.0f)) * MOTOR_DUTY_MAX) : 0;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, MOTOR_CHANNEL, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, MOTOR_CHANNEL);
}

static void haptic_tick(void *arg)
{
    (void)arg;
    portENTER_CRITICAL(&s_env_lock);
    const bool active = s_env.active;
    const env_kind_t kind = s_env.kind;
    const float t = (esp_timer_get_time() - s_env.t0_us) / 1000.0f;   /* ms */
    const float dur = (float)s_env.dur_ms, k = s_env.strength;
    bool pat_on = false;
    if (kind == ENV_PATTERN) {
        float acc = 0.0f;
        for (int i = 0; i < s_env.nseg; i++) {
            acc += s_env.seg[i];
            if (t < acc) {
                pat_on = (i & 1) == 0;
                break;
            }
        }
    }
    if (active && t >= dur) {
        s_env.active = false;
    }
    portEXIT_CRITICAL(&s_env_lock);

    if (!active || t >= dur) {
        motor_level(0);
        esp_timer_stop(s_motor_timer);
        return;
    }
    float l = k;
    if (kind == ENV_PULL) {
        const float attack = fminf(35.0f, dur * 0.2f);
        if (t < attack) {
            l = k * (t / attack);                              /* blade catches */
        } else {
            float p = (t - attack) / (dur - attack);           /* 0..1 through the pull */
            l = k * (1.0f - 0.7f * p);                         /* water lets go */
            l *= 0.85f + 0.15f * sinf(2.0f * 3.14159f * 0.018f * t);  /* ~18 Hz drag grain */
        }
    } else if (kind == ENV_RUMBLE) {
        float p = t / dur;
        float env = (p < 0.1f) ? (p / 0.1f) : (p > 0.75f ? (1.0f - p) / 0.25f : 1.0f);
        /* Choppy dual-frequency wave texture for rapids / surge / bonk */
        float tex = 0.65f + 0.25f * sinf(2.0f * 3.14159f * 0.025f * t)
                    + 0.10f * sinf(2.0f * 3.14159f * 0.061f * t);
        l = k * env * tex;
    } else if (kind == ENV_PATTERN) {
        l = pat_on ? k : 0.0f;
    }
    motor_level(l);
}

static bool s_haptics_on = true;

void board_haptics_enable(bool on)
{
    s_haptics_on = on;
    if (!on && s_motor_timer) {
        portENTER_CRITICAL(&s_env_lock);
        s_env.active = false;
        portEXIT_CRITICAL(&s_env_lock);
        motor_level(0);
        esp_timer_stop(s_motor_timer);
    }
}

bool board_haptics_enabled(void)
{
    return s_haptics_on;
}

static void haptic_start(env_kind_t kind, int ms, float strength)
{
    if (!s_motor_timer || ms <= 0 || !s_haptics_on) {
        return;
    }
    portENTER_CRITICAL(&s_env_lock);
    s_env.kind = kind;
    s_env.t0_us = esp_timer_get_time();
    s_env.dur_ms = ms;
    s_env.strength = strength;
    s_env.active = true;
    portEXIT_CRITICAL(&s_env_lock);
    esp_timer_stop(s_motor_timer);
    esp_timer_start_periodic(s_motor_timer, HAPTIC_TICK_MS * 1000);
    haptic_tick(NULL);
}

static void motor_init(void)
{
    const ledc_timer_config_t tc = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = MOTOR_TIMER,
        .freq_hz = 20000,              /* above hearing, so the motor doesn't whine */
        .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t cc = {
        .gpio_num = PIN_MOTOR,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = MOTOR_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = MOTOR_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    if (ledc_timer_config(&tc) != ESP_OK || ledc_channel_config(&cc) != ESP_OK) {
        ESP_LOGE(TAG, "motor PWM init failed");
        return;
    }
    const esp_timer_create_args_t ta = {.callback = haptic_tick, .name = "haptic"};
    esp_timer_create(&ta, &s_motor_timer);
}

static void imu_task(void *arg);

/* ---------- CST9220 capacitive touch (on-board I2C, 0x5A) ---------- */

static esp_lcd_touch_handle_t s_touch;

static esp_err_t touch_init(i2c_master_bus_handle_t bus)
{
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_CST9220_CONFIG();
    io_cfg.scl_speed_hz = 400000;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io), TAG, "touch IO failed");
    const esp_lcd_touch_config_t tc = {
        .x_max = LCD_W,
        .y_max = LCD_H,
        .rst_gpio_num = GPIO_NUM_NC,   /* reset line isn't on a GPIO we know of */
        .int_gpio_num = GPIO_NUM_NC,   /* polled once per frame, no IRQ needed */
    };
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_cst9220(io, &tc, &s_touch), TAG, "CST9220 not found");
    ESP_LOGI(TAG, "CST9220 touch ready");
    return ESP_OK;
}

bool board_touch_ok(void)
{
    return s_touch != NULL;
}

bool board_touch_read(int *x, int *y)
{
    if (!s_touch || esp_lcd_touch_read_data(s_touch) != ESP_OK) {
        return false;
    }
    esp_lcd_touch_point_data_t pt[1];
    uint8_t n = 0;
    if (esp_lcd_touch_get_data(s_touch, pt, &n, 1) != ESP_OK || n == 0) {
        return false;
    }
    *x = pt[0].x;
    *y = pt[0].y;
    return true;
}

esp_err_t board_init(void)
{
    vcc_on();

    /* Revision: trust eFuse, but confirm by finding the IMU on that revision's bus. */
    s_rev = read_rev_efuse();
    i2c_master_bus_handle_t bus = NULL;
    const int first = (s_rev == 10) ? 10 : 12;
    const int second = (first == 10) ? 12 : 10;
    int found = 0;
    for (int i = 0; i < 2 && !found; i++) {
        const int r = i ? second : first;
        const bool ok = (r == 12) ? probe_imu_bus(56, 3, &bus) : probe_imu_bus(0, 1, &bus);
        if (ok) {
            found = r;
        }
    }
    if (found) {
        s_rev = found;
    } else if (!s_rev) {
        s_rev = 12;
    }
    ESP_LOGI(TAG, "board revision v1.%d%s", s_rev == 10 ? 0 : 2, found ? "" : " (IMU not found)");

    if (bus && imu_init(bus) != ESP_OK) {
        ESP_LOGE(TAG, "IMU init failed — buttons still work as paddles");
        s_imu = NULL;
    }
    if (s_imu) {
        /* Second core, above the game loop: motion features need every sample. */
        xTaskCreatePinnedToCore(imu_task, "imu", 4096, NULL, 7, NULL, 1);
    }

    /* The speaker codec sits on the same on-board bus as the IMU. */
    if (!bus) {
        const i2c_master_bus_config_t bc = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = s_rev == 10 ? 0 : 56,
            .scl_io_num = s_rev == 10 ? 1 : 3,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        i2c_new_master_bus(&bc, &bus);
    }
    if (audio_init(bus, s_rev) != ESP_OK) {
        ESP_LOGE(TAG, "audio init failed — game runs silent");
    }

    ESP_RETURN_ON_ERROR(s_rev == 10 ? lcd_init(44, 42) : lcd_init(42, 44), TAG, "display init failed");

    if (bus && touch_init(bus) != ESP_OK) {
        ESP_LOGE(TAG, "touch init failed — menus still work with the buttons");
    }

    /* the battery's fuel gauge shares the on-board bus */
    if (bus && i2c_master_probe(bus, GAUGE_ADDR, 50) == ESP_OK) {
        const i2c_device_config_t gc = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = GAUGE_ADDR,
            .scl_speed_hz = 100000,
        };
        if (i2c_master_bus_add_device(bus, &gc, &s_gauge) != ESP_OK) {
            s_gauge = NULL;
        }
    }
    ESP_LOGI(TAG, "fuel gauge %s", s_gauge ? "found" : "not found");

    motor_init();

    const gpio_config_t btn = {
        .pin_bit_mask = (1ULL << PIN_BTN_AI) | (1ULL << PIN_BTN_BOOT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&btn);
    return ESP_OK;
}

int board_revision(void)
{
    return s_rev;
}

/* ---------- battery (BQ27220) and screen brightness ---------- */

static bool gauge_word(uint8_t cmd, uint16_t *out)
{
    uint8_t b[2];
    if (!s_gauge || i2c_master_transmit_receive(s_gauge, &cmd, 1, b, 2, 30) != ESP_OK) {
        return false;
    }
    *out = (uint16_t)(b[0] | (b[1] << 8));
    return true;
}

/* Charge from voltage: the gauge's own percentage assumes a far bigger battery
 * than the Mosaico's 65 mAh cell (it read 1% at 3.87 V), but its voltage and
 * current are measured directly. Typical Li-ion resting curve. */
static int pct_from_mv(float mv)
{
    static const struct { float mv; int pct; } curve[] = {
        {3300, 0}, {3600, 5}, {3690, 10}, {3730, 20}, {3760, 30}, {3790, 40},
        {3820, 50}, {3860, 60}, {3920, 70}, {4000, 80}, {4100, 90}, {4180, 100},
    };
    const int n = sizeof(curve) / sizeof(curve[0]);
    if (mv <= curve[0].mv) {
        return 0;
    }
    for (int i = 1; i < n; i++) {
        if (mv < curve[i].mv) {
            const float k = (mv - curve[i - 1].mv) / (curve[i].mv - curve[i - 1].mv);
            return curve[i - 1].pct + (int)(k * (curve[i].pct - curve[i - 1].pct) + 0.5f);
        }
    }
    return 100;
}

bool board_battery_read(board_batt_t *b)
{
    static float rest_mv;   /* smoothed resting voltage */
    uint16_t mv, cur;
    if (!gauge_word(0x08, &mv) || !gauge_word(0x0C, &cur)) {
        return false;
    }
    if (mv < 2500 || mv > 4600) {
        return false;      /* not a real Li-ion reading */
    }
    b->mv = mv;
    b->ma = (int16_t)cur;  /* + = charging, - = draining */
    b->charging = b->ma > 5;
    /* charging lifts the voltage and drawing current sags it: take out ~0.6 ohm of cell resistance */
    const float rest = mv - b->ma * 0.6f;
    rest_mv = rest_mv > 0.0f ? rest_mv + (rest - rest_mv) * 0.3f : rest;
    b->pct = pct_from_mv(rest_mv);
    return true;
}

void board_set_brightness(uint8_t level)
{
    if (!s_lcd_io) {
        return;
    }
    /* CO5300 over QSPI: write opcode 0x02, command in bits 8..15 */
    const int cmd = (0x02 << 24) | (0x51 << 8);
    esp_lcd_panel_io_tx_param(s_lcd_io, cmd, &level, 1);
}

void board_lcd_draw(int y0, int y1, const void *pixels)
{
    esp_lcd_panel_draw_bitmap(s_panel, 0, y0, LCD_W, y1, pixels);
}

bool board_imu_ok(void)
{
    return s_imu != NULL;
}

/* ---------- IMU sampling task: the only reader of the BMI270 ---------- */

#define IMU_PERIOD_MS 5   /* 200 Hz */

static imu_sample_t s_imu_last;
static bool s_imu_have;
static portMUX_TYPE s_imu_lock = portMUX_INITIALIZER_UNLOCKED;
static board_imu_cb_t s_imu_cb;

void board_imu_set_callback(board_imu_cb_t cb)
{
    s_imu_cb = cb;
}

static void imu_task(void *arg)
{
    (void)arg;
    const float acc_scale = 8.0f / 32768.0f;
    const float gyr_scale = 2000.0f / 32768.0f;
    TickType_t wake = xTaskGetTickCount();
    int64_t last_us = esp_timer_get_time();
    while (1) {
        struct bmi2_sens_data d = {0};
        if (bmi2_get_sensor_data(&d, s_imu) == BMI2_OK) {
            const int64_t now = esp_timer_get_time();
            const imu_sample_t s = {
                .ax = d.acc.x * acc_scale, .ay = d.acc.y * acc_scale, .az = d.acc.z * acc_scale,
                .gx = d.gyr.x * gyr_scale, .gy = d.gyr.y * gyr_scale, .gz = d.gyr.z * gyr_scale,
                .t_us = now,
            };
            portENTER_CRITICAL(&s_imu_lock);
            s_imu_last = s;
            s_imu_have = true;
            portEXIT_CRITICAL(&s_imu_lock);
            if (s_imu_cb) {
                s_imu_cb(&s, (now - last_us) / 1e6f);
            }
            last_us = now;
        }
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(IMU_PERIOD_MS));
    }
}

bool board_imu_sample(imu_sample_t *out)
{
    if (!s_imu) {
        return false;
    }
    portENTER_CRITICAL(&s_imu_lock);
    const bool have = s_imu_have;
    *out = s_imu_last;
    portEXIT_CRITICAL(&s_imu_lock);
    return have;
}

bool board_imu_read_all(float *ax, float *ay, float *az, float *gx, float *gy, float *gz)
{
    imu_sample_t s;
    if (!board_imu_sample(&s)) {
        return false;
    }
    if (ax) *ax = s.ax;
    if (ay) *ay = s.ay;
    if (az) *az = s.az;
    if (gx) *gx = s.gx;
    if (gy) *gy = s.gy;
    if (gz) *gz = s.gz;
    return true;
}

bool board_imu_read(float *ax, float *ay, float *az)
{
    return board_imu_read_all(ax, ay, az, NULL, NULL, NULL);
}

void board_vibrate(int ms)
{
    haptic_start(ENV_FLAT, ms, 1.0f);
}

void board_haptic_pull(int ms, float strength)
{
    haptic_start(ENV_PULL, ms, strength);
}

void board_haptic_pattern(const uint16_t *ms, int n, float strength)
{
    if (!s_motor_timer || !s_haptics_on || n <= 0) {
        return;
    }
    if (n > PATTERN_MAX) {
        n = PATTERN_MAX;
    }
    int total = 0;
    portENTER_CRITICAL(&s_env_lock);
    for (int i = 0; i < n; i++) {
        s_env.seg[i] = ms[i];
        total += ms[i];
    }
    s_env.nseg = n;
    portEXIT_CRITICAL(&s_env_lock);
    haptic_start(ENV_PATTERN, total, strength);
}

void board_haptic_rumble(int ms, float strength)
{
    haptic_start(ENV_RUMBLE, ms, strength);
}

bool board_btn_ai_down(void)
{
    return !gpio_get_level(PIN_BTN_AI);
}

bool board_btn_boot_down(void)
{
    return !gpio_get_level(PIN_BTN_BOOT);
}

bool board_btn_ai_pressed(void)
{
    static bool prev;
    const bool down = board_btn_ai_down();
    const bool edge = down && !prev;
    prev = down;
    return edge;
}

bool board_btn_boot_pressed(void)
{
    static bool prev;
    const bool down = board_btn_boot_down();
    const bool edge = down && !prev;
    prev = down;
    return edge;
}

bool board_button_down(void)
{
    return board_btn_ai_down() || board_btn_boot_down();
}

bool board_button_pressed(void)
{
    static bool prev;
    const bool down = board_button_down();
    const bool edge = down && !prev;
    prev = down;
    return edge;
}
