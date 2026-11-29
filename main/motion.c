/*
 * Motion features from the 200 Hz IMU stream.
 *
 * Shake/stride detection: low-pass each accel axis (tau 0.25 s) to estimate
 * gravity + slow tilt, high-pass = raw - low-pass. The axis with the most
 * high-pass energy is the shake axis; each crossing of +-STRIDE_G with the
 * opposite sign to the previous one is a stride. Hysteresis keeps small
 * jitter from counting.
 */

#include <math.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "board.h"
#include "motion.h"

#define STRIDE_G     0.35f   /* hysteresis threshold on the shake axis */
#define RATE_WINDOW  0.7f    /* seconds of stride history for the rate */
#define NHIST        48

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static struct {
    float lp[3];
    float var[3];
    int axis;
    int sign;
    int64_t stride_us[NHIST];
    int head;
    uint32_t strides;
    float energy;
    float peak_g;
    bool primed;
} M;

static void on_sample(const imu_sample_t *s, float dt)
{
    if (dt <= 0.0f || dt > 0.05f) {
        dt = 0.005f;
    }
    const float a[3] = {s->ax, s->ay, s->az};
    const float k_lp = 1.0f - expf(-dt / 0.25f);
    const float k_var = 1.0f - expf(-dt / 0.4f);
    const float k_en = 1.0f - expf(-dt / 0.15f);

    portENTER_CRITICAL(&s_lock);
    if (!M.primed) {
        for (int i = 0; i < 3; i++) {
            M.lp[i] = a[i];
        }
        M.primed = true;
    }
    float hp[3], mag2 = 0.0f;
    for (int i = 0; i < 3; i++) {
        M.lp[i] += (a[i] - M.lp[i]) * k_lp;
        hp[i] = a[i] - M.lp[i];
        M.var[i] += (hp[i] * hp[i] - M.var[i]) * k_var;
        mag2 += hp[i] * hp[i];
    }
    const float mag = sqrtf(mag2);
    M.energy += (mag - M.energy) * k_en;
    if (mag > M.peak_g) {
        M.peak_g = mag;
    }

    int ax = 0;
    for (int i = 1; i < 3; i++) {
        if (M.var[i] > M.var[ax]) {
            ax = i;
        }
    }
    if (ax != M.axis) {
        M.axis = ax;
        M.sign = 0;   /* new axis: wait for a clean crossing */
    }
    const float v = hp[M.axis];
    int stride = 0;
    if (v > STRIDE_G && M.sign <= 0) {
        stride = M.sign != 0;   /* first crossing only arms the detector */
        M.sign = 1;
    } else if (v < -STRIDE_G && M.sign >= 0) {
        stride = M.sign != 0;
        M.sign = -1;
    }
    if (stride) {
        M.strides++;
        M.stride_us[M.head] = s->t_us;
        M.head = (M.head + 1) % NHIST;
    }
    portEXIT_CRITICAL(&s_lock);
}

void motion_init(void)
{
    memset(&M, 0, sizeof(M));
    board_imu_set_callback(on_sample);
}

void motion_reset(void)
{
    portENTER_CRITICAL(&s_lock);
    memset(M.stride_us, 0, sizeof(M.stride_us));
    M.head = 0;
    M.strides = 0;
    M.peak_g = 0.0f;
    M.sign = 0;
    portEXIT_CRITICAL(&s_lock);
}

float motion_shake_rate(void)
{
    imu_sample_t s;
    if (!board_imu_sample(&s)) {
        return 0.0f;
    }
    const int64_t from = s.t_us - (int64_t)(RATE_WINDOW * 1e6f);
    int n = 0;
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < NHIST; i++) {
        if (M.stride_us[i] && M.stride_us[i] >= from) {
            n++;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return n / RATE_WINDOW;
}

uint32_t motion_stride_count(void)
{
    portENTER_CRITICAL(&s_lock);
    uint32_t n = M.strides;
    portEXIT_CRITICAL(&s_lock);
    return n;
}

float motion_shake_energy(void)
{
    portENTER_CRITICAL(&s_lock);
    float e = M.energy;
    portEXIT_CRITICAL(&s_lock);
    return e;
}

float motion_peak_g(void)
{
    portENTER_CRITICAL(&s_lock);
    float p = M.peak_g;
    portEXIT_CRITICAL(&s_lock);
    return p;
}

void motion_clear_peak(void)
{
    portENTER_CRITICAL(&s_lock);
    M.peak_g = 0.0f;
    portEXIT_CRITICAL(&s_lock);
}
