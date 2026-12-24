#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "state.h"

#define UPLOAD_LINE_MAX 48            /* cp4-video writes at most 47 bytes */

void state_init(struct cp4_state *s, const char *wake_reason) {
    memset(s, 0, sizeof *s);
    s->wake_reason = wake_reason;
    s->battery = s->temperature = s->wifi_signal = ST_NULL;
    s->charging = s->charger_connected = s->night_mode = s->screen = TRI_NULL;
    s->talking = TRI_OFF;
}

const char *wake_reason_name(int source) {
    switch (source) {
    case 1: return "home";
    case 2: return "doorbell";
    case 3: return "network";
    case 4: return "motion";
    default: return "other";
    }
}

void state_set_battery(struct cp4_state *s, const int32_t words[4]) {
    int32_t level = words[0], charge = words[1], source = words[2];
    if (level < 0 || level > 100) return;
    s->battery = level;
    s->temperature = words[3];
    s->charging = charge == 1 ? TRI_ON : charge == 0 || charge == 3 ? TRI_OFF : TRI_NULL;
    s->charge_state = charge == 0 ? "not_charging" : charge == 1 ? "charging" :
                      charge == 3 ? "charged" : NULL;
    s->charger_connected = source == 3 ? TRI_ON : source == 2 ? TRI_OFF : TRI_NULL;
    s->power_source = source == 2 ? "battery" : source == 3 ? "usb" : NULL;
}

/* "YYYY-MM-DD/HHMMSS.ts": nothing in it needs JSON escaping. */
static int is_clip_name(const char *s) {
    static const char shape[] = "0000-00-00/000000.ts";
    if (strlen(s) != sizeof shape - 1) return 0;
    for (size_t i = 0; i < sizeof shape - 1; i++) {
        if (shape[i] == '0' ? s[i] < '0' || s[i] > '9' : s[i] != shape[i]) return 0;
    }
    return 1;
}

static void set_upload(struct cp4_state *s, const char *line, int clip_needs_ok) {
    static const char *const outcomes[] = { "ok", "skipped", "unreachable", "refused" };
    if (strlen(line) >= UPLOAD_LINE_MAX) return;
    size_t len = strcspn(line, " ");
    for (size_t i = 0; i < sizeof outcomes / sizeof outcomes[0]; i++) {
        if (strlen(outcomes[i]) != len || memcmp(line, outcomes[i], len)) continue;
        strcpy(s->clip_upload, outcomes[i]);
        if ((i == 0 || !clip_needs_ok) && line[len] == ' ' && is_clip_name(line + len + 1))
            strcpy(s->last_clip, line + len + 1);
    }
}

void state_set_upload(struct cp4_state *s, const char *line) {
    set_upload(s, line, 1);
}

void state_restore_upload(struct cp4_state *s, const char *line) {
    set_upload(s, line, 0);
}

int state_upload_line(char *out, size_t cap, const struct cp4_state *s) {
    if (!s->clip_upload[0]) return 0;
    int n = snprintf(out, cap, "%s%s%s", s->clip_upload, s->last_clip[0] ? " " : "", s->last_clip);
    return n < 0 || (size_t)n >= cap ? 0 : n;
}

void state_clear_live(struct cp4_state *s) {
    s->screen = TRI_NULL;
    s->talking = TRI_NULL;
    s->wifi_signal = ST_NULL;
}

int state_ready(const struct cp4_state *s) {
    return s->battery != ST_NULL && s->night_mode != TRI_NULL && s->screen != TRI_NULL &&
           s->wifi_signal != ST_NULL;
}

int state_due(const struct cp4_state *now, const struct cp4_state *sent,
              uint64_t now_ms, uint64_t sent_ms) {
    uint64_t age = now_ms - sent_ms;
    if (age >= STATE_HEARTBEAT_MS) return 1;
    if (now->wifi_signal != sent->wifi_signal && age >= WIFI_MIN_INTERVAL_MS) return 1;
    /* Any other key: compare the documents with the signal left out of it. */
    struct cp4_state same_signal = *now;
    same_signal.wifi_signal = sent->wifi_signal;
    char a[512], b[512];
    if (state_build(a, sizeof a, &same_signal) < 0 || state_build(b, sizeof b, sent) < 0) return 1;
    return strcmp(a, b) != 0;
}

struct writer { char *out; size_t cap, len; int full; };

__attribute__((format(printf, 2, 3)))
static void add(struct writer *w, const char *format, ...) {
    if (w->full) return;
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(w->out + w->len, w->cap - w->len, format, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= w->cap - w->len) w->full = 1;
    else w->len += (size_t)n;
}

static void add_number(struct writer *w, const char *key, int32_t v) {
    if (v == ST_NULL) add(w, ",\"%s\":null", key);
    else add(w, ",\"%s\":%d", key, (int)v);
}

static void add_text(struct writer *w, const char *key, const char *v) {
    if (!v || !v[0]) add(w, ",\"%s\":null", key);
    else add(w, ",\"%s\":\"%s\"", key, v);
}

static void add_tri(struct writer *w, const char *key, int v) {
    add_text(w, key, v == TRI_ON ? "ON" : v == TRI_OFF ? "OFF" : NULL);
}

int state_build(char *out, size_t cap, const struct cp4_state *s) {
    struct writer w = { out, cap, 0, cap == 0 };
    add(&w, "{\"wake_reason\":\"%s\"", s->wake_reason);
    int all = s->unsupported;
    if (all || s->battery != ST_NULL) {
        add_number(&w, "battery", s->battery);
        add_number(&w, "temperature", s->temperature);
        add_tri(&w, "charging", s->charging);
        add_tri(&w, "charger_connected", s->charger_connected);
        add_text(&w, "power_source", s->power_source);
        add_text(&w, "charge_state", s->charge_state);
    }
    if (all || s->night_mode != TRI_NULL) add_tri(&w, "night_mode", s->night_mode);
    add_tri(&w, "screen", s->screen);
    add_number(&w, "wifi_signal", s->wifi_signal);
    add_tri(&w, "talking", s->talking);
    if (all || s->clip_upload[0]) add_text(&w, "clip_upload", s->clip_upload);
    if (all || s->last_clip[0]) add_text(&w, "last_clip", s->last_clip);
    add(&w, "}");
    return w.full ? -1 : (int)w.len;
}
