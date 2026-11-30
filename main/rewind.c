#include <math.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "rewind.h"

static const char *TAG = "rewind";

#define FPS_MAX   60          /* frames per second we budget for */
#define BEST_SECS 16.0f       /* longest attempt we keep */

typedef struct {
    uint8_t *data;            /* cap frames of snap_size bytes */
    float *time;              /* frame times */
    int cap, head, count;     /* ring: next write at head */
} track_t;

static struct {
    const event_def_t *ev;
    size_t size;
    track_t live, best;
    bool have_best;
    float clock;
    float finish;             /* < 0 = not marked */
    /* playback */
    const track_t *src;
    int first, n;             /* frames to play: ring positions first .. first + n - 1 */
    float t0, t1, pt, speed;
    int at;
} R;

static void track_free(track_t *t)
{
    heap_caps_free(t->data);
    heap_caps_free(t->time);
    memset(t, 0, sizeof(*t));
}

static bool track_alloc(track_t *t, int cap, size_t size)
{
    if (t->cap == cap && t->data && R.size == size) {
        t->head = t->count = 0;
        return true;
    }
    track_free(t);
    t->data = heap_caps_malloc((size_t)cap * size, MALLOC_CAP_SPIRAM);
    t->time = heap_caps_malloc((size_t)cap * sizeof(float), MALLOC_CAP_SPIRAM);
    if (!t->data || !t->time) {
        track_free(t);
        return false;
    }
    t->cap = cap;
    return true;
}

static inline int ring(const track_t *t, int i)
{
    return ((i % t->cap) + t->cap) % t->cap;
}

static void save_state(uint8_t *dst)
{
    if (R.ev->snapshot) {
        R.ev->snapshot(dst);
    } else {
        memcpy(dst, R.ev->state, R.size);
    }
}

static void load_state(const uint8_t *src)
{
    if (R.ev->restore) {
        R.ev->restore(src);
    } else {
        memcpy(R.ev->state, src, R.size);
    }
}

void rewind_begin(const event_def_t *ev)
{
    const size_t size = ev ? ev->state_size : 0;
    const bool same = R.ev == ev;
    R.ev = ev;
    R.have_best = false;
    R.clock = 0.0f;
    R.finish = -1.0f;
    R.src = NULL;
    if (!ev || !size || (!ev->state && !ev->snapshot)) {
        R.ev = NULL;
        return;
    }
    const float secs = ev->replay_secs > 0.0f ? ev->replay_secs : 6.0f;
    const int live_cap = (int)(fmaxf(secs, BEST_SECS) * FPS_MAX);
    const int best_cap = live_cap;
    if (!same || R.size != size) {
        track_free(&R.live);
        track_free(&R.best);
    }
    R.size = size;
    if (!track_alloc(&R.live, live_cap, size) || !track_alloc(&R.best, best_cap, size)) {
        ESP_LOGW(TAG, "no memory for replays (%u bytes/frame)", (unsigned)size);
        R.ev = NULL;
        return;
    }
    ESP_LOGI(TAG, "%s: %u bytes/frame, %d frames", ev->name, (unsigned)size, live_cap);
}

void rewind_record(float dt)
{
    if (!R.ev) {
        return;
    }
    R.clock += dt;
    track_t *t = &R.live;
    save_state(t->data + (size_t)t->head * R.size);
    t->time[t->head] = R.clock;
    t->head = ring(t, t->head + 1);
    if (t->count < t->cap) {
        t->count++;
    }
}

void rewind_attempt_done(bool best)
{
    if (!R.ev) {
        return;
    }
    if ((best || !R.have_best) && R.live.count > 1) {
        /* copy the attempt in order into the best track (until there is a
         * valid best, the latest attempt stands in, so all-fouls still replay) */
        const int first = ring(&R.live, R.live.head - R.live.count);
        for (int i = 0; i < R.live.count; i++) {
            const int k = ring(&R.live, first + i);
            memcpy(R.best.data + (size_t)i * R.size, R.live.data + (size_t)k * R.size, R.size);
            R.best.time[i] = R.live.time[k];
        }
        R.best.count = R.live.count;
        R.best.head = ring(&R.best, R.live.count);
        R.have_best = true;
    }
    R.live.head = R.live.count = 0;
}

void rewind_mark_finish(void)
{
    if (R.ev && R.finish < 0.0f) {
        R.finish = R.clock;
    }
}

bool rewind_show_finish(void)
{
    if (!R.ev || R.finish < 0.0f || R.live.count < 2) {
        return false;
    }
    const track_t *t = &R.live;
    const int first = ring(t, t->head - t->count);
    int best = -1;
    float bd = 1e9f;
    for (int i = 0; i < t->count; i++) {
        const int k = ring(t, first + i);
        const float d = fabsf(t->time[k] - R.finish);
        if (d < bd) {
            bd = d;
            best = k;
        }
    }
    if (best < 0 || bd > 0.1f) {
        return false;
    }
    load_state(t->data + (size_t)best * R.size);
    return true;
}

bool rewind_available(void)
{
    return R.ev && (R.have_best ? R.best.count > 1 : R.live.count > 1);
}

bool rewind_is_best_attempt(void)
{
    return R.have_best;
}

void rewind_play(float speed)
{
    if (!rewind_available()) {
        return;
    }
    R.src = R.have_best ? &R.best : &R.live;
    const track_t *t = R.src;
    int first = ring(t, t->head - t->count);
    int n = t->count;
    if (!R.have_best) {
        /* races: only the last few seconds */
        const float secs = R.ev->replay_secs > 0.0f ? R.ev->replay_secs : 6.0f;
        float tend = t->time[ring(t, t->head - 1)];
        if (R.finish >= 0.0f && R.finish + 1.5f < tend) {
            /* drop the frames after the finish (+1.5 s) */
            tend = R.finish + 1.5f;
            while (n > 2 && t->time[ring(t, first + n - 1)] > tend) {
                n--;
            }
        }
        while (n > 2 && t->time[first] < tend - secs) {
            first = ring(t, first + 1);
            n--;
        }
    }
    R.first = first;
    R.n = n;
    R.t0 = t->time[first];
    R.t1 = t->time[ring(t, first + n - 1)];
    R.pt = R.t0;
    R.at = 0;
    R.speed = speed;
    load_state(t->data + (size_t)first * R.size);
}

bool rewind_step(float dt)
{
    if (!R.src) {
        return false;
    }
    R.pt += dt * R.speed;
    const track_t *t = R.src;
    while (R.at + 1 < R.n && t->time[ring(t, R.first + R.at + 1)] <= R.pt) {
        R.at++;
    }
    load_state(t->data + (size_t)ring(t, R.first + R.at) * R.size);
    if (R.pt >= R.t1) {
        R.src = NULL;
        return false;
    }
    return true;
}

float rewind_progress(void)
{
    if (R.t1 <= R.t0) {
        return 1.0f;
    }
    const float k = (R.pt - R.t0) / (R.t1 - R.t0);
    return k < 0.0f ? 0.0f : (k > 1.0f ? 1.0f : k);
}
