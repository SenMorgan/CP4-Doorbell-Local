/* The daily network-wake counter kept in its own retained topic. Pure.
 * day is days since 1970 of the camera clock, -1 = unknown. */
#ifndef CP4_WAKE_COUNT_H
#define CP4_WAKE_COUNT_H

#include <stddef.h>

struct wake_count { long day, count, prev; };

/* 0 ok, -1 anything else than a sane counter (other keys are ignored). */
int wake_count_parse(const char *json, size_t len, struct wake_count *out);
/* The counter after one more network wake. stored NULL = none; today -1 = clock not set. */
struct wake_count wake_count_next(const struct wake_count *stored, long today);
/* {"day":D,"count":C,"prev":P}: the length, or -1 if it does not fit. */
int wake_count_json(char *out, size_t cap, const struct wake_count *w);

#endif
