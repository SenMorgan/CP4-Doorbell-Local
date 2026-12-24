#include "events.h"

#define BELL_STEP_MAX 10        /* more new rings than this in one poll is not plausible */
#define HOME_CONFIRM_MS 600     /* one more poll: was it the screen-on of going to sleep? */
#define SRC_HOME 1
#define SRC_BELL 2

void ev_init(struct ev_state *s, int wake_source, int first_run, int32_t bell_base) {
    *s = (struct ev_state){ .bell_base = bell_base, .screen = -1, .off_request = -1,
                            .boot_skip = wake_source == SRC_HOME || wake_source == SRC_BELL,
                            .first_run = first_run };
}

static void home_later(struct ev_state *s, uint64_t now_ms) {
    if (!s->home_pending) s->home_due = now_ms + HOME_CONFIRM_MS;
    s->home_pending++;
}

void ev_step(struct ev_state *s, const struct ev_input *in, struct ev_output *out) {
    *out = (struct ev_output){ 0 };
    int bell_changed = 0;
    int32_t count = in->bell_count;
    if (count >= 0) {
        if (count < s->bell_base || count - s->bell_base > BELL_STEP_MAX) {
            out->bell_resync = 1;                    /* send nothing */
            s->bell_base = count;
        } else if (count > s->bell_base) {
            bell_changed = 1;
            out->doorbell_presses = count - s->bell_base;
            s->bell_base = count;
        }
    }
    out->bell_base = s->bell_base;

    if (in->sleeping) { s->home_due = 0; s->home_pending = 0; }
    if (in->screen_ok) {
        int32_t screen = in->screen, off = in->off_request;
        out->screen_changed = screen != s->screen || off != s->off_request;
        long age = in->now_s - (long)in->ring_time;
        if (s->screen >= 0 && (s->screen == 0 || s->screen == 2) && screen == 1) {
            int ring = bell_changed || (in->ring_time > 0 && age >= -3 && age <= 3);
            if (s->boot_skip) s->boot_skip = 0;
            else if (!ring && !in->sleeping) home_later(s, in->now_ms);
        } else if (s->screen < 0 && (screen == 1 || screen == 2)) {
            /* First look at the screen. A motion or network wake does not turn it
             * on, so a screen already on (or on and off again) means a press
             * before telemetry started: a ring or the Home button. */
            int ring = bell_changed || s->bell_base > 0 ||
                       (in->ring_time > 0 && age >= -30 && age <= 3);
            if (s->first_run && !s->boot_skip && !ring && !in->sleeping) home_later(s, in->now_ms);
            s->boot_skip = 0;
        }
        /* The screen may already be off by this poll. */
        if (s->off_request == 0 && off == 1 && s->screen == 1 && !in->sleeping)
            out->home_presses++;
        s->screen = screen;
        s->off_request = off;
    }
    if (s->home_due && in->now_ms >= s->home_due) {
        s->home_due = 0;
        if (!in->sleeping) out->home_presses += s->home_pending;
        s->home_pending = 0;
    }
}
