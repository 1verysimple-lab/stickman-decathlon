/*
 * Sound for the kayak game: ES8311 codec over I2S, NS4150B speaker amp, and a
 * multi-voice software mixer with variable-pitch playback, procedural synth
 * chimes (combo notes, boost sweeps, impacts), and speed-reactive water rush.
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
#define NTONE         6     /* procedural chimes / sweeps */
#define FADE_IN       48    /* 3 ms ramp on every voice start: no click */
#define MIX_FRAMES    256

extern const uint8_t splash_wav_start[] asm("_binary_splash_wav_start");
extern const uint8_t splash_wav_end[]   asm("_binary_splash_wav_end");
extern const uint8_t horn_wav_start[]   asm("_binary_horn_wav_start");
extern const uint8_t horn_wav_end[]     asm("_binary_horn_wav_end");
extern const uint8_t count_wav_start[]  asm("_binary_321row_wav_start");
extern const uint8_t count_wav_end[]    asm("_binary_321row_wav_end");

extern const uint8_t bang_wav_start[] asm("_binary_bang_wav_start");
extern const uint8_t bang_wav_end[]   asm("_binary_bang_wav_end");
extern const uint8_t bell_wav_start[] asm("_binary_bell_wav_start");
extern const uint8_t bell_wav_end[]   asm("_binary_bell_wav_end");
extern const uint8_t cheer_wav_start[] asm("_binary_cheer_wav_start");
extern const uint8_t cheer_wav_end[]   asm("_binary_cheer_wav_end");
extern const uint8_t clack_wav_start[] asm("_binary_clack_wav_start");
extern const uint8_t clack_wav_end[]   asm("_binary_clack_wav_end");
extern const uint8_t fanfare_wav_start[] asm("_binary_fanfare_wav_start");
extern const uint8_t fanfare_wav_end[]   asm("_binary_fanfare_wav_end");
extern const uint8_t ooh_wav_start[] asm("_binary_ooh_wav_start");
extern const uint8_t ooh_wav_end[]   asm("_binary_ooh_wav_end");
extern const uint8_t rumble_wav_start[] asm("_binary_rumble_wav_start");
extern const uint8_t rumble_wav_end[]   asm("_binary_rumble_wav_end");
extern const uint8_t scrape_wav_start[] asm("_binary_scrape_wav_start");
extern const uint8_t scrape_wav_end[]   asm("_binary_scrape_wav_end");
extern const uint8_t splash_big_wav_start[] asm("_binary_splash_big_wav_start");
extern const uint8_t splash_big_wav_end[]   asm("_binary_splash_big_wav_end");
extern const uint8_t stroke_wav_start[] asm("_binary_stroke_wav_start");
extern const uint8_t stroke_wav_end[]   asm("_binary_stroke_wav_end");
extern const uint8_t thock_wav_start[] asm("_binary_thock_wav_start");
extern const uint8_t thock_wav_end[]   asm("_binary_thock_wav_end");
extern const uint8_t thud_wav_start[] asm("_binary_thud_wav_start");
extern const uint8_t thud_wav_end[]   asm("_binary_thud_wav_end");
extern const uint8_t whistle_wav_start[] asm("_binary_whistle_wav_start");
extern const uint8_t whistle_wav_end[]   asm("_binary_whistle_wav_end");
extern const uint8_t whoosh_wav_start[] asm("_binary_whoosh_wav_start");
extern const uint8_t whoosh_wav_end[]   asm("_binary_whoosh_wav_end");

typedef struct {
    const int16_t *pcm;
    int start, end, fade_start;  /* sample indices */
} clip_t;

typedef struct {
    const clip_t *clip;
    float pos;
    float rate;
    float gain;
} voice_t;

typedef struct {
    bool active;
    float phase;
    float freq0;
    float freq1;
    float gain;
    int pos;
    int total;
} tone_t;

typedef struct {
    const uint8_t *ev;     /* (note, ticks) pairs */
    int n, i;
    int left;              /* samples left in the current note */
    int len;               /* samples in the current note */
    float inc, phase;
    int note;
} tune_voice_t;

static struct {
    tune_voice_t v[2];     /* 0 = melody (pulse), 1 = bass (triangle) */
    bool on;
    float gain, fade;      /* fade 1 = playing, ramps to 0 when stopping */
    bool stopping;
} s_tune;

#define TICK_SAMPLES (SAMPLE_RATE / 100)

static clip_t s_clips[SND_COUNT_];
static voice_t s_voice[NVOICE];
static tone_t s_tone[NTONE];
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static esp_codec_dev_handle_t s_dev;
static bool s_audio_on = true;
static float s_water_target = 0.0f;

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

void audio_enable(bool on)
{
    s_audio_on = on;
}

bool audio_enabled(void)
{
    return s_audio_on;
}

void audio_set_water_level(float level)
{
    if (level < 0.0f) level = 0.0f;
    if (level > 1.0f) level = 1.0f;
    s_water_target = level;
}

void audio_play_pitch(sound_t snd, float gain, float pitch)
{
    if (!s_dev || !s_audio_on || gain <= 0.01f) {
        return;
    }
    const clip_t *c = &s_clips[snd];
    if (!c->pcm || c->end <= c->start) {
        return;
    }
    if (pitch < 0.5f) pitch = 0.5f;
    if (pitch > 2.0f) pitch = 2.0f;

    portENTER_CRITICAL(&s_lock);
    int best = 0;
    float best_left = 1e9f;
    for (int i = 0; i < NVOICE; i++) {
        if (!s_voice[i].clip) {
            best = i;
            break;
        }
        float left = ((float)s_voice[i].clip->end - s_voice[i].pos) / s_voice[i].rate;
        if (left < best_left) {
            best_left = left;
            best = i;
        }
    }
    s_voice[best] = (voice_t){.clip = c, .pos = (float)c->start, .rate = pitch, .gain = gain};
    portEXIT_CRITICAL(&s_lock);
}

static void tune_next(tune_voice_t *v)
{
    if (v->i >= v->n) {
        v->ev = NULL;
        return;
    }
    v->note = v->ev[2 * v->i];
    v->len = v->left = v->ev[2 * v->i + 1] * TICK_SAMPLES;
    v->inc = v->note ? 440.0f * powf(2.0f, (v->note - 69) / 12.0f) / SAMPLE_RATE : 0.0f;
    v->i++;
}

void audio_tune_play(const uint8_t *mel, int nmel, const uint8_t *bas, int nbas, float gain)
{
    portENTER_CRITICAL(&s_lock);
    memset(&s_tune, 0, sizeof(s_tune));
    s_tune.v[0] = (tune_voice_t){.ev = mel, .n = nmel};
    s_tune.v[1] = (tune_voice_t){.ev = bas, .n = nbas};
    tune_next(&s_tune.v[0]);
    tune_next(&s_tune.v[1]);
    s_tune.gain = gain;
    s_tune.fade = 1.0f;
    s_tune.on = true;
    portEXIT_CRITICAL(&s_lock);
}

void audio_tune_stop(void)
{
    s_tune.stopping = true;
}

bool audio_tune_playing(void)
{
    return s_tune.on;
}

/* Mix the anthem into acc[]: pulse melody + triangle bass, short attack and a
 * little release at the end of every note so repeated notes are heard. */
static void tune_mix(float *acc, int frames, bool on)
{
    if (!s_tune.on) {
        return;
    }
    for (int k = 0; k < 2; k++) {
        tune_voice_t *v = &s_tune.v[k];
        for (int i = 0; i < frames && v->ev; i++) {
            if (v->left <= 0) {
                tune_next(v);
                if (!v->ev) {
                    break;
                }
            }
            const int age = v->len - v->left;
            float env = age < 64 ? age / 64.0f : 1.0f;
            if (age > 64) {
                env = age < 3264 ? 1.0f - 0.35f * (age - 64) / 3200.0f : 0.65f;   /* decay to sustain */
            }
            if (v->left < 240) {
                env *= v->left / 240.0f;                             /* release */
            }
            v->phase += v->inc;
            if (v->phase >= 1.0f) {
                v->phase -= 1.0f;
            }
            float w;
            if (k == 0) {
                w = (v->phase < 0.25f ? 1.0f : -0.33f) * 0.55f;      /* 25% pulse */
            } else {
                w = (v->phase < 0.5f ? 4.0f * v->phase - 1.0f : 3.0f - 4.0f * v->phase) * 0.9f;   /* triangle */
            }
            if (v->note && on) {
                acc[i] += w * env * s_tune.gain * s_tune.fade * 9000.0f;
            }
            v->left--;
        }
    }
    if (s_tune.stopping) {
        s_tune.fade -= (float)frames / (0.2f * SAMPLE_RATE);
        if (s_tune.fade <= 0.0f) {
            s_tune.on = false;
        }
    }
    if (!s_tune.v[0].ev && !s_tune.v[1].ev) {
        s_tune.on = false;
    }
}

void audio_play(sound_t snd, float gain)
{
    audio_play_pitch(snd, gain, 1.0f);
}

void audio_tone(float freq_start, float freq_end, int ms, float gain)
{
    if (!s_dev || !s_audio_on || gain <= 0.01f || ms <= 0) {
        return;
    }
    int total = (ms * SAMPLE_RATE) / 1000;
    if (total < 32) total = 32;

    portENTER_CRITICAL(&s_lock);
    int best = 0, best_left = 1 << 30;
    for (int i = 0; i < NTONE; i++) {
        if (!s_tone[i].active) {
            best = i;
            break;
        }
        int left = s_tone[i].total - s_tone[i].pos;
        if (left < best_left) {
            best_left = left;
            best = i;
        }
    }
    s_tone[best] = (tone_t){
        .active = true,
        .phase = 0.0f,
        .freq0 = freq_start,
        .freq1 = freq_end,
        .gain = gain,
        .pos = 0,
        .total = total,
    };
    portEXIT_CRITICAL(&s_lock);
}

static void mixer_task(void *arg)
{
    (void)arg;
    static int16_t out[MIX_FRAMES * 2];
    static float acc[MIX_FRAMES];
    uint32_t rng = 0x12345678u;
    float water_lp1 = 0.0f, water_lp2 = 0.0f;
    float water_lvl = 0.0f;

    while (1) {
        memset(acc, 0, sizeof(acc));
        const bool on = s_audio_on;

        portENTER_CRITICAL(&s_lock);
        for (int v = 0; v < NVOICE; v++) {
            voice_t *vc = &s_voice[v];
            if (!vc->clip) {
                continue;
            }
            const clip_t *c = vc->clip;
            const float end_f = (float)(c->end - 1);
            for (int i = 0; i < MIX_FRAMES && vc->pos < end_f; i++, vc->pos += vc->rate) {
                int idx = (int)vc->pos;
                float frac = vc->pos - (float)idx;
                float s0 = (float)c->pcm[idx];
                float s1 = (float)c->pcm[idx + 1];
                float sample = s0 + (s1 - s0) * frac;

                float env = 1.0f;
                const float age = vc->pos - (float)c->start;
                if (age < FADE_IN) {
                    env = age / (float)FADE_IN;
                }
                if (idx >= c->fade_start && c->end > c->fade_start) {
                    env *= ((float)c->end - vc->pos) / (float)(c->end - c->fade_start);
                }
                if (on) {
                    acc[i] += sample * vc->gain * env;
                }
            }
            if (vc->pos >= end_f) {
                vc->clip = NULL;
            }
        }

        for (int t = 0; t < NTONE; t++) {
            tone_t *tn = &s_tone[t];
            if (!tn->active) {
                continue;
            }
            const float inv_tot = 1.0f / (float)tn->total;
            for (int i = 0; i < MIX_FRAMES && tn->pos < tn->total; i++, tn->pos++) {
                float p = (float)tn->pos * inv_tot;
                float f = tn->freq0 + (tn->freq1 - tn->freq0) * p;
                tn->phase += (2.0f * 3.14159265f * f) / (float)SAMPLE_RATE;
                if (tn->phase > 6.2831853f) tn->phase -= 6.2831853f;
                /* Smooth percussive bell-like envelope: fast attack, warm exponential decay. */
                float env = (tn->pos < 96) ? ((float)tn->pos / 96.0f) : (1.0f - p) * (1.0f - 0.35f * p);
                /* Fundamental + gentle 2nd harmonic for sparkle on the small speaker. */
                float wave = 0.8f * sinf(tn->phase) + 0.2f * sinf(2.0f * tn->phase);
                if (on) {
                    acc[i] += wave * env * tn->gain * 11000.0f;
                }
            }
            if (tn->pos >= tn->total) {
                tn->active = false;
            }
        }
        tune_mix(acc, MIX_FRAMES, on);
        portEXIT_CRITICAL(&s_lock);

        /* Subtle speed-reactive water rush ambience (band-shaped noise). */
        const float target = on ? s_water_target : 0.0f;
        for (int i = 0; i < MIX_FRAMES; i++) {
            water_lvl += (target - water_lvl) * 0.0015f;
            if (water_lvl > 0.004f) {
                rng ^= rng << 13;
                rng ^= rng >> 17;
                rng ^= rng << 5;
                float n = ((float)(int32_t)rng) * (1.0f / 2147483648.0f);
                /* Low-pass + high-pass difference gives pleasant rushing water texture */
                water_lp1 += (n - water_lp1) * (0.14f + 0.14f * water_lvl);
                water_lp2 += (water_lp1 - water_lp2) * 0.025f;
                acc[i] += (water_lp1 - water_lp2) * water_lvl * 2800.0f;
            }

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
    load_clip(&s_clips[SND_BANG], bang_wav_start, bang_wav_end, 0.0f, 0.0f, 0.05f);
    load_clip(&s_clips[SND_BELL], bell_wav_start, bell_wav_end, 0.0f, 0.0f, 0.15f);
    load_clip(&s_clips[SND_CHEER], cheer_wav_start, cheer_wav_end, 0.0f, 0.0f, 0.3f);
    load_clip(&s_clips[SND_CLACK], clack_wav_start, clack_wav_end, 0.0f, 0.0f, 0.02f);
    load_clip(&s_clips[SND_FANFARE], fanfare_wav_start, fanfare_wav_end, 0.0f, 0.0f, 0.12f);
    load_clip(&s_clips[SND_OOH], ooh_wav_start, ooh_wav_end, 0.0f, 0.0f, 0.15f);
    load_clip(&s_clips[SND_RUMBLE], rumble_wav_start, rumble_wav_end, 0.0f, 0.0f, 0.15f);
    load_clip(&s_clips[SND_SCRAPE], scrape_wav_start, scrape_wav_end, 0.0f, 0.0f, 0.08f);
    load_clip(&s_clips[SND_SPLASH_BIG], splash_big_wav_start, splash_big_wav_end, 0.0f, 0.0f, 0.15f);
    load_clip(&s_clips[SND_STROKE], stroke_wav_start, stroke_wav_end, 0.0f, 0.0f, 0.04f);
    load_clip(&s_clips[SND_THOCK], thock_wav_start, thock_wav_end, 0.0f, 0.0f, 0.03f);
    load_clip(&s_clips[SND_THUD], thud_wav_start, thud_wav_end, 0.0f, 0.0f, 0.05f);
    load_clip(&s_clips[SND_WHISTLE], whistle_wav_start, whistle_wav_end, 0.0f, 0.0f, 0.06f);
    load_clip(&s_clips[SND_WHOOSH], whoosh_wav_start, whoosh_wav_end, 0.0f, 0.0f, 0.05f);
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
