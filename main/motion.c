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
    float take_dyn, take_up;   /* peaks since the last motion_take_peaks() */
    float take_gyro;
    float spin_rate, spin_deg;
    float lpf[3];              /* fast low-pass for rhythm tilting */
    float ref[3];              /* tilt reference (unit gravity vector) */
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
            M.lpf[i] = a[i];
        }
        M.primed = true;
    }
    const float k_fast = 1.0f - expf(-dt / 0.04f);
    float hp[3], mag2 = 0.0f;
    for (int i = 0; i < 3; i++) {
        M.lpf[i] += (a[i] - M.lpf[i]) * k_fast;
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
    if (mag > M.take_dyn) {
        M.take_dyn = mag;
    }
    /* The low-pass vector points "up" (an accelerometer at rest reads +1 g
     * against gravity), so lifting the board adds along it. */
    const float gl = sqrtf(M.lp[0] * M.lp[0] + M.lp[1] * M.lp[1] + M.lp[2] * M.lp[2]);
    if (gl > 0.3f) {
        const float up = (hp[0] * M.lp[0] + hp[1] * M.lp[1] + hp[2] * M.lp[2]) / gl;
        if (up > M.take_up) {
            M.take_up = up;
        }
        /* spin around the vertical: gyro projected on the gravity direction */
        const float yaw = (s->gx * M.lp[0] + s->gy * M.lp[1] + s->gz * M.lp[2]) / gl;
        M.spin_rate += (yaw - M.spin_rate) * (1.0f - expf(-dt / 0.1f));
        M.spin_deg += yaw * dt;
    }
    const float gyro = sqrtf(s->gx * s->gx + s->gy * s->gy + s->gz * s->gz);
    if (gyro > M.take_gyro) {
        M.take_gyro = gyro;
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

void motion_take_peaks(float *dyn_g, float *up_g)
{
    portENTER_CRITICAL(&s_lock);
    if (dyn_g) *dyn_g = M.take_dyn;
    if (up_g) *up_g = M.take_up;
    M.take_dyn = 0.0f;
    M.take_up = 0.0f;
    portEXIT_CRITICAL(&s_lock);
}

static float fast_axis(int i)
{
    portENTER_CRITICAL(&s_lock);
    const float n = sqrtf(M.lpf[0] * M.lpf[0] + M.lpf[1] * M.lpf[1] + M.lpf[2] * M.lpf[2]);
    const float v = n > 0.3f ? M.lpf[i] / n : 0.0f;
    portEXIT_CRITICAL(&s_lock);
    return v;
}

static volatile bool s_mirror;   /* daily challenge MIRROR: left is right */

void motion_set_mirror(bool on)
{
    s_mirror = on;
}

float motion_roll(void)
{
    const float r = fast_axis(0);   /* same axis the kayak rows with */
    return s_mirror ? -r : r;
}

float motion_pitch(void)
{
    return fast_axis(1);
}

float motion_take_gyro_peak(void)
{
    portENTER_CRITICAL(&s_lock);
    const float g = M.take_gyro;
    M.take_gyro = 0.0f;
    portEXIT_CRITICAL(&s_lock);
    return g;
}

float motion_spin_rate(void)
{
    portENTER_CRITICAL(&s_lock);
    const float r = M.spin_rate;
    portEXIT_CRITICAL(&s_lock);
    return r;
}

float motion_spin_deg(void)
{
    portENTER_CRITICAL(&s_lock);
    const float d = M.spin_deg;
    portEXIT_CRITICAL(&s_lock);
    return d;
}

void motion_spin_zero(void)
{
    portENTER_CRITICAL(&s_lock);
    M.spin_deg = 0.0f;
    portEXIT_CRITICAL(&s_lock);
}

void motion_set_tilt_ref(void)
{
    portENTER_CRITICAL(&s_lock);
    const float n = sqrtf(M.lp[0] * M.lp[0] + M.lp[1] * M.lp[1] + M.lp[2] * M.lp[2]);
    for (int i = 0; i < 3; i++) {
        M.ref[i] = n > 0.1f ? M.lp[i] / n : (i == 2);
    }
    portEXIT_CRITICAL(&s_lock);
}

float motion_tilt_deg(void)
{
    portENTER_CRITICAL(&s_lock);
    const float n = sqrtf(M.lp[0] * M.lp[0] + M.lp[1] * M.lp[1] + M.lp[2] * M.lp[2]);
    float dot = n > 0.1f ? (M.lp[0] * M.ref[0] + M.lp[1] * M.ref[1] + M.lp[2] * M.ref[2]) / n : 1.0f;
    portEXIT_CRITICAL(&s_lock);
    dot = dot > 1.0f ? 1.0f : (dot < -1.0f ? -1.0f : dot);
    return acosf(dot) * 57.2958f;
}
