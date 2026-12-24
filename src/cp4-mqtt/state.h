/* The JSON state document (<slug>/state) and when to send it. Pure. */
#ifndef CP4_STATE_H
#define CP4_STATE_H

#include <stddef.h>
#include <stdint.h>

#ifndef STATE_HEARTBEAT_MS
#define STATE_HEARTBEAT_MS 30000
#endif
#ifndef WIFI_MIN_INTERVAL_MS
#define WIFI_MIN_INTERVAL_MS 10000   /* the signal wobbles: not more often than this */
#endif

#define ST_NULL INT32_MIN
enum tri { TRI_NULL = -1, TRI_OFF = 0, TRI_ON = 1 };

struct cp4_state {
    const char *wake_reason;                             /* never NULL */
    int32_t battery, temperature, wifi_signal;           /* ST_NULL = null */
    int charging, charger_connected, night_mode, screen, talking;   /* enum tri */
    const char *power_source, *charge_state;             /* NULL = null */
    char clip_upload[16], last_clip[32];                 /* "" = null */
    int unsupported;        /* nothing will ever be read: send every key, as null */
};

/* Everything null, except the wake reason and talking (off). */
void state_init(struct cp4_state *s, const char *wake_reason);
const char *wake_reason_name(int source);
/* words: level %, charge code, power source code, temperature C. An implausible level
 * leaves the state as it is. */
void state_set_battery(struct cp4_state *s, const int32_t words[4]);
/* line: "<outcome>[ <clip>]" without the line feed. An unknown outcome changes nothing. */
void state_set_upload(struct cp4_state *s, const char *line);
/* Reads back what state_upload_line wrote: the clip counts with any outcome. */
void state_restore_upload(struct cp4_state *s, const char *line);
/* "<outcome>[ <last clip>]": what must outlive the boot. Length, 0 = nothing yet. */
int state_upload_line(char *out, size_t cap, const struct cp4_state *s);
/* Nulls what is only true while the camera is awake. */
void state_clear_live(struct cp4_state *s);
/* Whether everything that becomes readable a few seconds into a boot is there. */
int state_ready(const struct cp4_state *s);
int state_due(const struct cp4_state *now, const struct cp4_state *sent,
              uint64_t now_ms, uint64_t sent_ms);
/* The keys that outlive a boot in Home Assistant are left out while they are null,
 * unless "unsupported" is set. Returns the length, or -1 if it does not fit. */
int state_build(char *out, size_t cap, const struct cp4_state *s);

#endif
