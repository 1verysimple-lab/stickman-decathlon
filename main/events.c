#include <math.h>
#include <stdio.h>
#include <string.h>
#include "event.h"

const event_def_t *const g_events[EV_COUNT] = {
    [EV_100M]     = &ev_dash100,
    [EV_LONGJUMP] = &ev_longjump,
    [EV_SHOTPUT]  = &ev_shotput,
    [EV_HIGHJUMP] = &ev_highjump,
    [EV_400M]     = &ev_run400,
    [EV_HURDLES]  = &ev_hurdles,
    [EV_DISCUS]   = &ev_discus,
    [EV_JAVELIN]  = &ev_javelin,
    [EV_ARCHERY]  = &ev_archery,
    [EV_KAYAK]    = &ev_kayak,
};

/*
 * Own points table: 1000 points at pts_ref, 0 at pts_zero, on a gentle power
 * curve so improving a good result is worth a bit more than improving a weak one.
 */
int event_points(const event_def_t *ev, float perf)
{
    if (!ev || perf < 0.0f) {
        return 0;
    }
    float k = (ev->pts_zero - perf) / (ev->pts_zero - ev->pts_ref);
    if (k <= 0.0f) {
        return 0;
    }
    float pts = 1000.0f * powf(k, 1.35f);
    return pts > 1400.0f ? 1400 : (int)lroundf(pts);
}

void event_format(const event_def_t *ev, float perf, char *buf, int len)
{
    if (perf < 0.0f) {
        snprintf(buf, len, "FOUL");
    } else if (strcmp(ev->unit, "PTS") == 0) {
        snprintf(buf, len, "%.0f PTS", perf);   /* archery scores are whole points */
    } else {
        snprintf(buf, len, "%.2f %s", perf, ev->unit);
    }
}
