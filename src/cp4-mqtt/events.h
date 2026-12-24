/* Button presses made while the camera is awake, inferred from what the vendor
 * app keeps in memory. One step per poll. Pure.
 *
 * The doorbell has a counter. The Home button has none, so it is read from the
 * screen: an off-request that appears while the screen is on is the press that
 * turns it off, and a screen that turns on without a ring is the press that
 * turns it on. */
#ifndef CP4_EVENTS_H
#define CP4_EVENTS_H

#include <stdint.h>

struct ev_state {
    int32_t bell_base;          /* doorbell presses of this boot already reported */
    int32_t screen, off_request;                  /* previous poll, -1 = none yet */
    int boot_skip;              /* the next screen-on is the boot GUI, not a press */
    int first_run;              /* first start of the service in this boot */
    int home_pending;
    uint64_t home_due;          /* 0 = nothing pending */
};

struct ev_input {
    int32_t bell_count;                    /* -1 = unreadable */
    int screen_ok;                         /* the three values below were read */
    int32_t screen, off_request, ring_time;
    int sleeping;                          /* going to sleep, or unreadable */
    long now_s;                            /* camera clock */
    uint64_t now_ms;                       /* monotonic */
};

struct ev_output {
    int doorbell_presses, home_presses;
    int bell_resync;                       /* the counter was implausible */
    int32_t bell_base;                     /* what to remember as reported */
    int screen_changed;                    /* for the log */
};

/* The vendor app's counter starts at 0 each boot and does not include a press
 * that woke the camera, so bell_base is 0 even before it can be read; after a
 * restart it is what was already reported. */
void ev_init(struct ev_state *s, int wake_source, int first_run, int32_t bell_base);
void ev_step(struct ev_state *s, const struct ev_input *in, struct ev_output *out);

#endif
