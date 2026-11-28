/*
 * Sound for the kayak game: ES8311 codec over I2S, NS4150B speaker amp, and a
 * tiny software mixer so splashes can overlap each other and the horn.
 *
 * WAVs are embedded at build time (16 kHz mono 16-bit PCM). The splash file has
 * ~0.3 s of quiet lead-in before the hit and a long tail, so we play only the
 * 0.25 s .. 1.0 s slice with a fade-out: the splash lands right on the stroke and
 * doesn't smear across fast strokes. The source file stays untouched.
 */

#include <string.h>
#include <math.h>
#include "audio.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "es8311_codec.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "audio";

#define SAMPLE_RATE   16000
#define PIN_I2S_MCLK  54
#define PIN_I2S_BCLK  37
#define PIN_I2S_WS    49
#define PIN_I2S_DOUT  52
#define PIN_PA_EN     45
#define PIN_CODEC_PWR 56    /* v1.0 only: codec 3V3 gate, active-high */
#define ES8311_ADDR   0x32  /* 8-bit form of 7-bit 0x19, as esp_codec_dev expects */
#define SPEAKER_VOL   80    /* codec output volume, 0..100 */

#define NVOICE        10    /* enough that splashes are never cut off mid-sound */
#define FADE_IN       48    /* 3 ms ramp on every voice start: no click */
#define MIX_FRAMES    256

extern const uint8_t splash_wav_start[] asm("_binary_splash_wav_start");
extern const uint8_t splash_wav_end[]   asm("_binary_splash_wav_end");
extern const uint8_t horn_wav_start[]   asm("_binary_horn_wav_start");
extern const uint8_t horn_wav_end[]     asm("_binary_horn_wav_end");
extern const uint8_t count_wav_start[]  asm("_binary_321row_wav_start");
extern const uint8_t count_wav_end[]    asm("_binary_321row_wav_end");

typedef struct {
    const int16_t *pcm;
    int start, end, fade_start;  /* sample indices */
} clip_t;

typedef struct {
    const clip_t *clip;
    int pos;
    float gain;
} voice_t;

static clip_t s_clips[SND_COUNT_];
static voice_t s_voice[NVOICE];
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static esp_codec_dev_handle_t s_dev;

/* Find the PCM payload of a RIFF/WAVE blob. Returns sample count, 0 on failure. */
static int wav_pcm(const uint8_t *wav, const uint8_t *end, const int16_t **pcm)
{
    if (end - wav < 12 || memcmp(wav, "RIFF", 4) || memcmp(wav + 8, "WAVE", 4)) {
        return 0;
    }
    const uint8_t *p = wav + 12;
    while (p + 8 <= end) {
        uint32_t size = p[4] | (p[5] << 8) | (p[6] << 16) | ((uint32_t)p[7] << 24);
        if (!memcmp(p, "fmt ", 4) && size >= 16) {
            uint16_t fmt = p[8] | (p[9] << 8), ch = p[10] | (p[11] << 8), bits = p[22] | (p[23] << 8);
            uint32_t rate = p[12] | (p[13] << 8) | (p[14] << 16) | ((uint32_t)p[15] << 24);
            if (fmt != 1 || ch != 1 || bits != 16 || rate != SAMPLE_RATE) {
                ESP_LOGE(TAG, "unsupported WAV: fmt=%u ch=%u bits=%u rate=%lu", fmt, ch, bits, (unsigned long)rate);
                return 0;
            }
        }
        if (!memcmp(p, "data", 4)) {
            if (p + 8 + size > end) {
                size = end - (p + 8);
            }
            *pcm = (const int16_t *)(p + 8);
            return (int)(size / 2);
        }
        p += 8 + size + (size & 1);
    }
    return 0;
}

static void load_clip(clip_t *c, const uint8_t *s, const uint8_t *e, float t0, float t1, float fade)
{
    int n = wav_pcm(s, e, &c->pcm);
    c->start = (int)(t0 * SAMPLE_RATE);
    c->end = t1 > 0 ? (int)(t1 * SAMPLE_RATE) : n;
    if (c->end > n) {
        c->end = n;
    }
    if (c->start > c->end) {
        c->start = c->end;
    }
    c->fade_start = c->end - (int)(fade * SAMPLE_RATE);
    if (c->fade_start < c->start) {
        c->fade_start = c->start;
    }
}

void audio_play(sound_t snd, float gain)
{
    if (!s_dev || gain <= 0.01f) {
        return;
    }
    const clip_t *c = &s_clips[snd];
    if (!c->pcm || c->end <= c->start) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    /* Free slot, else steal the voice closest to finishing. */
    int best = 0, best_left = 1 << 30;
    for (int i = 0; i < NVOICE; i++) {
        if (!s_voice[i].clip) {
            best = i;
            break;
        }
        int left = s_voice[i].clip->end - s_voice[i].pos;
        if (left < best_left) {
            best_left = left;
            best = i;
        }
    }
    s_voice[best] = (voice_t) {.clip = c, .pos = c->start, .gain = gain};
    portEXIT_CRITICAL(&s_lock);
}

static void mixer_task(void *arg)
{
    (void)arg;
    static int16_t out[MIX_FRAMES * 2];
    static float acc[MIX_FRAMES];
    while (1) {
        memset(acc, 0, sizeof(acc));
        portENTER_CRITICAL(&s_lock);
        for (int v = 0; v < NVOICE; v++) {
            voice_t *vc = &s_voice[v];
            if (!vc->clip) {
                continue;
            }
            const clip_t *c = vc->clip;
            for (int i = 0; i < MIX_FRAMES && vc->pos < c->end; i++, vc->pos++) {
                float env = 1.0f;
                const int age = vc->pos - c->start;
                if (age < FADE_IN) {
                    env = (float)age / FADE_IN;
                }
                if (vc->pos >= c->fade_start && c->end > c->fade_start) {
                    env *= (float)(c->end - vc->pos) / (float)(c->end - c->fade_start);
                }
                acc[i] += c->pcm[vc->pos] * vc->gain * env;
            }
            if (vc->pos >= c->end) {
                vc->clip = NULL;
            }
        }
        portEXIT_CRITICAL(&s_lock);
        for (int i = 0; i < MIX_FRAMES; i++) {
            float x = acc[i];
            /* soft knee above ~75% so stacked sounds squash instead of crackling */
            const float knee = 24000.0f;
            if (x > knee) {
                x = knee + (x - knee) / (1.0f + (x - knee) / 8000.0f);
            } else if (x < -knee) {
                x = -knee + (x + knee) / (1.0f - (x + knee) / 8000.0f);
            }
            int16_t s = (int16_t)fmaxf(-32767.0f, fminf(32767.0f, x));
            out[2 * i] = s;      /* L */
            out[2 * i + 1] = s;  /* R (ES8311 is mono; feed both slots) */
        }
        esp_codec_dev_write(s_dev, out, sizeof(out));  /* blocks at the I2S rate */
    }
}

esp_err_t audio_init(i2c_master_bus_handle_t bus, int rev)
{
    ESP_RETURN_ON_FALSE(bus, ESP_ERR_INVALID_ARG, TAG, "no I2C bus");

    load_clip(&s_clips[SND_SPLASH], splash_wav_start, splash_wav_end, 0.25f, 1.0f, 0.35f);
    load_clip(&s_clips[SND_HORN], horn_wav_start, horn_wav_end, 0.0f, 0.0f, 0.15f);
    /* Played untrimmed: the game's countdown timing is keyed to this file's word onsets. */
    load_clip(&s_clips[SND_COUNTDOWN], count_wav_start, count_wav_end, 0.0f, 0.0f, 0.05f);
    ESP_LOGI(TAG, "splash %d samples, horn %d samples",
             s_clips[SND_SPLASH].end - s_clips[SND_SPLASH].start, s_clips[SND_HORN].end - s_clips[SND_HORN].start);

    if (rev == 10) {
        const gpio_config_t g = {.pin_bit_mask = 1ULL << PIN_CODEC_PWR, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&g);
        gpio_set_level(PIN_CODEC_PWR, 1);
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    i2s_chan_handle_t tx = NULL;
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&cc, &tx, NULL), TAG, "I2S channel failed");
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = PIN_I2S_MCLK,
            .bclk = PIN_I2S_BCLK,
            .ws = PIN_I2S_WS,
            .dout = PIN_I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
        },
    };
    sc.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &sc), TAG, "I2S std init failed");

    audio_codec_i2s_cfg_t i2s_cfg = {.port = I2S_NUM_0, .tx_handle = tx};
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    audio_codec_i2c_cfg_t i2c_cfg = {.port = I2C_NUM_0, .addr = ES8311_ADDR, .bus_handle = bus};
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    ESP_RETURN_ON_FALSE(data_if && ctrl_if && gpio_if, ESP_FAIL, TAG, "codec interfaces failed");

    es8311_codec_cfg_t es = {
        .ctrl_if = ctrl_if,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = PIN_PA_EN,
        .pa_reverted = false,
        .use_mclk = true,
    };
    const audio_codec_if_t *codec_if = es8311_codec_new(&es);
    ESP_RETURN_ON_FALSE(codec_if, ESP_FAIL, TAG, "ES8311 not responding");

    esp_codec_dev_cfg_t dc = {.dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = codec_if, .data_if = data_if};
    s_dev = esp_codec_dev_new(&dc);
    ESP_RETURN_ON_FALSE(s_dev, ESP_FAIL, TAG, "codec device failed");
    esp_codec_dev_sample_info_t fs = {.bits_per_sample = 16, .channel = 2, .sample_rate = SAMPLE_RATE};
    if (esp_codec_dev_open(s_dev, &fs) != ESP_CODEC_DEV_OK) {
        s_dev = NULL;
        ESP_LOGE(TAG, "codec open failed");
        return ESP_FAIL;
    }
    esp_codec_dev_set_out_vol(s_dev, SPEAKER_VOL);

    xTaskCreate(mixer_task, "mixer", 4096, NULL, 6, NULL);
    ESP_LOGI(TAG, "speaker ready");
    return ESP_OK;
}
