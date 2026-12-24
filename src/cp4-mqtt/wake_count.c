#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wake_count.h"

#define COUNT_MAX 100000L
#define JSON_MAX 256

static int number(const char *json, const char *key, long lo, long hi, long *out) {
    const char *at = strstr(json, key);
    if (!at) return -1;
    at += strlen(key);
    char *end;
    long v = strtol(at, &end, 10);
    if (end == at || v < lo || v > hi) return -1;
    *out = v;
    return 0;
}

int wake_count_parse(const char *json, size_t len, struct wake_count *out) {
    char text[JSON_MAX];
    if (len >= sizeof text) return -1;
    memcpy(text, json, len);
    text[len] = 0;
    struct wake_count w;
    if (number(text, "\"day\":", -1, 1000000, &w.day) ||
        number(text, "\"count\":", 0, COUNT_MAX, &w.count) ||
        number(text, "\"prev\":", 0, COUNT_MAX, &w.prev)) return -1;
    *out = w;
    return 0;
}

struct wake_count wake_count_next(const struct wake_count *stored, long today) {
    struct wake_count w = { today, 1, 0 };
    if (!stored) return w;
    if (today < 0 || today == stored->day) {
        w = *stored;
        if (w.count < COUNT_MAX) w.count++;
    } else if (stored->day >= 0 && today == stored->day + 1) {
        w.prev = stored->count;
    }
    return w;
}

int wake_count_json(char *out, size_t cap, const struct wake_count *w) {
    int n = snprintf(out, cap, "{\"day\":%ld,\"count\":%ld,\"prev\":%ld}", w->day, w->count, w->prev);
    return n < 0 || (size_t)n >= cap ? -1 : n;
}
